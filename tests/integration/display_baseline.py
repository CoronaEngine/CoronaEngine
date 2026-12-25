"""Capture and compare deterministic Display regressions on a GPU test machine.

python tests/integration/display_baseline.py BUILD_DIR OUT_DIR [--reference OTHER_DIR]
Each case tracks CPU image uploads, Display steps that produced a new output
receipt, and successful presentations of one layer per window. Host timestamps
mark the end of those steps and include scripted pauses, resizes and retries.
Recreate older references that counted individual Vulkan presentation attempts.
"""
import argparse
import json
import os
from pathlib import Path
import re
import statistics
import struct
import subprocess

MEASUREMENT = "display-steps-v1"


def capture(build, output, config, case, run):
    raw = output / f"{case}-{run}.rgba16f"
    result = subprocess.run(
        ["ctest", "--test-dir", str(build), "-C", config, "-V", "--no-tests=error",
         "-R", f"^UiMultiSurfaceSmoke-{case}$"],
        env=dict(os.environ, CORONA_RUN_GPU_SMOKE="1", CORONA_DISPLAY_CAPTURE=str(raw)),
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=210,
    )
    log = output / f"{case}-{run}.log"
    log.write_bytes(result.stdout)
    text = result.stdout.decode(errors="replace")
    header = re.search(
        r"DisplayCapture start_ns=(\d+) width=(\d+) height=(\d+) encoded=([01]) "
        r"uploads=(\d+) composites=(\d+) presents=(\d+)", text,
    )
    if result.returncode or not header:
        raise RuntimeError(f"Failed or skipped {case}, see {log}")
    start, width, height, encoded, uploads, composites, count = map(int, header.groups())
    presents = [int(ts) for ts in re.findall(r"DisplayPresent end_ns=(\d+)", text)]
    if (not 0 < count <= composites or len(presents) != count or
            any(b < a for a, b in zip([start, *presents], presents)) or
            not width or not height or not raw.is_file() or raw.stat().st_size != width * height * 8):
        raise RuntimeError(f"Incomplete or inconsistent Display capture in {log}")
    return {
        "width": width, "height": height, "encoded": encoded,
        "uploads": uploads, "composites": composites, "presents": count,
        "first_ms": (presents[0] - start) / 1e6,
        "intervals_ms": [(b - a) / 1e6 for a, b in zip(presents, presents[1:])],
    }


def compare(output, ref, case, run, actual, expected):
    for key in ("width", "height", "encoded", "uploads", "composites", "presents"):
        if actual[key] != expected[key]:
            raise ValueError(f"{case}: {key} changed from {expected[key]} to {actual[key]}")
    # Nonnegative, finite binary16 samples use monotonically increasing bit patterns.
    def bits(path):
        return (v for v, in struct.iter_unpack("<H", path.read_bytes()))
    samples = zip(bits(output / f"{case}-{run}.rgba16f"), bits(ref / f"{case}-0.rgba16f"), strict=True)
    delta = max(abs(a - b) for a, b in samples)
    if delta > 2:
        raise ValueError(f"{case}: maximum channel error {delta} ULP exceeds 2")
    return delta


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("build", type=Path)
    args.add_argument("output", type=Path)
    args.add_argument("--config", default="RelWithDebInfo")
    args.add_argument("--repeat", default=3, type=int)
    args.add_argument("--reference", type=Path)
    options = args.parse_args()
    out = options.output.resolve()
    ref = options.reference
    if options.repeat < 1 or (ref and ref.resolve() == out):
        args.error("Use at least one repeat and separate reference/output directories")
    out.mkdir(parents=True, exist_ok=True)
    baseline = json.loads((ref / "summary.json").read_text()) if ref else {}
    if ref and baseline.get("measurement") != MEASUREMENT:
        args.error("Incompatible Display reference. Capture a new baseline without --reference.")
    results = {"measurement": MEASUREMENT}
    for case in ("scene-only", "ui-only", "cpu-html", "present-cache"):
        rows = results[case] = []
        for run in range(options.repeat):
            row = capture(options.build, out, options.config, case, run)
            rows.append(row)
            if ref or run:
                row["max_ulp"] = compare(out, ref or out, case, run, row,
                                         baseline[case][0] if ref else rows[0])
        print(case, "median first ms", round(statistics.median(r["first_ms"] for r in rows), 3),
              "uploads/composites/presents", *(rows[0][k] for k in ("uploads", "composites", "presents")))
    (out / "summary.json").write_text(json.dumps(results, indent=2) + "\n")


if __name__ == "__main__":
    main()
