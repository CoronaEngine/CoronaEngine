"""Run the headless SDK consumer, validate all RGBA channels and export lossless previews."""

import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
import struct
import subprocess
import time
import zlib

W, H = 127, 73
TEXTURE = [(255, 35, 13, 255), (32, 204, 174, 128), (24, 85, 180, 0),
           (109, 0, 250, 127), (32, 128, 255, 255), (128, 220, 55, 180),
           (200, 200, 20, 66), (255, 255, 255, 200), (22, 55, 65, 250)]
HALF = struct.Struct("<4e")


def half(pixel):
    return HALF.unpack(HALF.pack(*pixel))


def decode(c):
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def encode(c):
    return 12.92 * c if c <= 0.0031308 else 1.055 * c ** (1 / 2.4) - 0.055


def mix(a, b, t):
    return tuple(x + (y - x) * t for x, y in zip(a, b))


def over(fg, bg):
    return half((*[fg[c] + (1 - fg[3]) * bg[c] for c in range(3)], 1))


def unorm(c):
    return min(255, max(0, round(c * 255)))


def render_cpu(background):
    def shade(x, y):
        if not (2 <= x < W - 3 and 3 <= y < H - 2):
            return (0.,) * 4
        tex = TEXTURE[int((y + 0.5) * 3 / H) * 3 + int((x + 0.5) * 3 / W)]
        alpha = tex[3] / 255 * 0.5
        rgb = [decode(c / 255) * tint ** 2.2 * alpha for c, tint in zip(tex, (0.8, 0.6, 0.9))]
        return half((*rgb, alpha))

    def warp(x, y):
        phase = ((x + 0.5 - 0.25 * y) / 8 + 0.125) % 1
        sx = min(W - 1, max(0, x + (2 * phase - 1) * 2.25))
        left = y * W + int(sx)
        return half(mix(ui[left], ui[min(left + 1, (y + 1) * W - 1)], sx % 1))

    def scene(x, y):
        # Display decodes each sRGB tap before bilinear filtering.
        if not (5 <= x < W - 5 and 4 <= y < H - 4):
            return (0.,) * 3
        sx = (x - 5 + 0.5) * W / (W - 10) - 0.5
        sy = (y - 4 + 0.5) * H / (H - 8) - 0.5
        i = int(sy) * W + int(sx)
        return mix(mix(decoded[i], decoded[i + 1], sx % 1),
                   mix(decoded[i + W], decoded[i + W + 1], sx % 1), sy % 1)

    xy = [(x, y) for y in range(H) for x in range(W)]
    ui = [shade(x, y) for x, y in xy]
    warped = [warp(x, y) for x, y in xy]
    optics = [over(fg, bg) for fg, bg in zip(warped, background)]
    decoded = [tuple(map(decode, p[:3])) for p in optics]
    linear = [over(fg, scene(x, y)) for fg, (x, y) in zip(ui, xy)]
    srgb = [half((*map(encode, p[:3]), 1)) for p in linear]
    packed = [tuple(unorm(c) / 255 for c in p) for p in optics]
    return dict(ui=ui, warp=warped, optics=optics, display_linear=linear, display_srgb=srgb, screenshot=packed)


def png(path, pixels):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    rgba = bytes(unorm(c) for p in pixels for c in p)
    rows = b"".join(b"\0" + rgba[i:i + W * 4] for i in range(0, len(rgba), W * 4))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", W, H, 8, 6, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def read_pixels(path):
    raw = path.read_bytes()
    if path.suffix == ".rgba8":
        pixels = [tuple(c / 255 for c in p) for p in struct.iter_unpack("4B", raw)]
    else:
        pixels = list(HALF.iter_unpack(raw))
    if len(pixels) != W * H or not all(math.isfinite(c) for p in pixels for c in p):
        raise ValueError(f"Invalid pixel data in {path}")
    return pixels, hashlib.sha256(raw).hexdigest()


def compare(actual, expected, tolerance):
    errors = [abs(a - b) for p, q in zip(actual, expected) for a, b in zip(p, q)]
    worst = max(errors)
    index = errors.index(worst)
    return dict(max_abs=worst, rmse=math.sqrt(sum(e * e for e in errors) / len(errors)),
                worst_xy_channel=[index // 4 % W, index // 4 // W, index % 4],
                # Subtracting two normalized bytes can round one LSB slightly above 1/255.
                tolerance=tolerance, passed=worst <= tolerance or math.isclose(worst, tolerance, rel_tol=1e-12))


def run(args):
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    if args.reference and Path(args.reference).resolve() == out:
        raise ValueError("Use separate build and reference directories")
    background = [half((x / W, y / H, ((x + y) % 17) / 16, 1.)) for y in range(H) for x in range(W)]
    (out / "texture.rgba8").write_bytes(bytes(c for t in TEXTURE for c in t))
    (out / "background.rgba16f").write_bytes(b"".join(HALF.pack(*p) for p in background))
    if args.reference:
        for name in ("texture.rgba8", "background.rgba16f"):
            if (out / name).read_bytes() != (Path(args.reference) / name).read_bytes():
                raise ValueError(f"Baseline input differs: {name}")
    start = time.perf_counter()
    expected = render_cpu(background)
    cpu_ms = (time.perf_counter() - start) * 1000
    subprocess.run([args.executable, out], check=True)
    with (out / "frames.csv").open(newline="", encoding="utf-8") as stream:
        frames = [{key: float(value) for key, value in row.items()} for row in csv.DictReader(stream)]
    if [f["frame"] for f in frames] != list(range(6)):
        raise ValueError("Expected a cold frame and five measured frames")
    report = dict(width=W, height=H, horizon_dir=args.sdk, compiler=args.compiler,
                  reference=args.reference or None, cpu_reference_ms=cpu_ms,
                  first_frame_ms=float((out / "first_frame_ms.txt").read_text()),
                  frames=frames, frame_submissions=len(frames), frame_waits=len(frames),
                  output_bytes=0,
                  median_submit_wait_ms=float((out / "submit_wait_ms.txt").read_text()),
                  stages={}, passed=True)
    for name, pixels in expected.items():
        path = out / (name + (".rgba8" if name == "screenshot" else ".rgba16f"))
        actual, digest = read_pixels(path)
        report["output_bytes"] += path.stat().st_size
        png(out / (name + ".png"), actual)
        # Allow sRGB texture conversion, half-precision stores and 8-bit packing.
        limit = 1 / 255 if name == "screenshot" else 0.003
        cpu = compare(actual, pixels, limit)
        stage = dict(sha256=digest, cpu=cpu)
        report["passed"] &= cpu["passed"]
        if args.reference:
            old, old_digest = read_pixels(Path(args.reference) / path.name)
            stage["reference"] = compare(actual, old, 0)
            stage["reference"]["byte_identical"] = old_digest == digest
            report["passed"] &= stage["reference"]["passed"] and old_digest == digest
        report["stages"][name] = stage
    result = json.dumps(report, indent=2, allow_nan=False)
    (out / "metrics.json").write_text(result + "\n", encoding="utf-8")
    print(result)
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("executable")
    parser.add_argument("output", type=Path)
    parser.add_argument("--reference")
    parser.add_argument("--sdk")
    parser.add_argument("--compiler")
    raise SystemExit(run(parser.parse_args()))
