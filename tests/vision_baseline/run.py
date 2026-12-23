"""Run isolated PT and ReSTIR probes, preserving each image and timing trace."""
import argparse
import array
import hashlib
import json
import math
import os
from pathlib import Path
import statistics
import subprocess


def read_pixels(path):
    values = array.array("f")
    values.frombytes(path.read_bytes())
    return values


def difference(left, right):
    a, b = read_pixels(left), read_pixels(right)
    if len(a) != len(b) or not a:
        raise ValueError("Image dimensions differ or are empty")
    delta = [abs(x - y) for x, y in zip(a, b)]
    return {"max_abs": max(delta), "rmse": math.sqrt(statistics.fmean(v * v for v in delta))}


def trace_kernels(cache):
    # Never infer a shader execution mode from device capability flags alone.
    result = {}
    for source in (cache / "slang_cache").glob("*.slang"):
        with source.open("rb") as handle:
            header = handle.read(8192)
        for key in ("OC_RAY_QUERY", "OC_RAY_PIPELINE", "OC_SOFTWARE_TRACE"):
            if f"#define {key} 1".encode() in header:
                result.setdefault(key, []).append(source.name)
    if not result:
        raise RuntimeError(f"No ray traversal kernel found under {cache}")
    return {key: sorted(names) for key, names in result.items()}


def process(folder, reference):
    data = json.loads((folder / "frames.json").read_text())
    frames = data.pop("frames")
    steady = frames[data["warmup"]:data["warmup"] + data["samples"]]
    elapsed = [row["frame_ms"] for row in steady]
    # Each non-empty submission in src/gpu.h advances the queue serial. Use
    # consecutive capture-free frames to exclude the probe's own downloads.
    deltas = [b["last_submission_serial"] - a["last_submission_serial"]
              for a, b in zip(steady, steady[1:]) if not a["capture_bytes"]]
    replay = data["warmup"] + data["samples"] + data["motion_frames"]
    first = folder / frames[0]["image"]
    result = {
        "setup_ms": data["setup_ms"],
        "first_frame_ms": frames[0]["frame_ms"],
        "steady_median_ms": statistics.median(elapsed),
        "steady_p95_ms": sorted(elapsed)[math.ceil(.95 * len(elapsed)) - 1],
        "steady_median_serial_delta": statistics.median(deltas) if deltas else None,
        "steady_median_denoise_ms": statistics.median(row["denoise_ms"] for row in steady),
        "max_sampled_allocation_bytes": max(f["allocation_bytes"] for f in frames),
        "capture_bytes": sum(f["capture_bytes"] for f in frames),
        "camera_motion": difference(folder / frames[replay - 1]["image"],
                                    folder / frames[replay - data["motion_frames"] - 1]["image"]),
        "reset_vs_first": difference(first, folder / frames[replay]["image"]),
        "software_trace": data["software_trace"],
        "pictures": {},
    }
    stage_key = "gpu_stage_ms" if "gpu_stage_ms" in data else "synchronized_stage_ms"
    result[stage_key] = data[stage_key]
    if result["camera_motion"]["max_abs"] == 0:
        raise RuntimeError("Camera motion produced an unchanged image")
    for frame in frames:
        if "image" not in frame:
            continue
        file = folder / frame["image"]
        pixels = read_pixels(file)
        if len(pixels) != data["width"] * data["height"] * 4:
            raise ValueError(f"Unexpected file size for {file}")
        rgb = bytes(max(0, min(255, round(c * 255))) for i, c in enumerate(pixels) if i % 4 != 3)
        header = f"P6\n{data['width']} {data['height']}\n255\n".encode()
        file.with_suffix(".ppm").write_bytes(header + rgb)
        result["pictures"][file.name] = {
            "sha256": hashlib.sha256(file.read_bytes()).hexdigest(),
            "vs_round_1": difference(file, reference / file.name),
        }
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--runtime", action="append", type=Path, default=[],
                        help="Additional runtime directory, e.g. the packaged host or CEF Release directory")
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--warmup", type=int, default=120)
    parser.add_argument("--samples", type=int, default=600)
    parser.add_argument("--mode", choices=["pt", "rt", "both"], default="both")
    args = parser.parse_args()
    if min(args.rounds, args.warmup, args.samples) <= 0:
        parser.error("rounds, warmup and samples must be positive")
    exe = args.exe.resolve(strict=True)
    root = args.output.resolve()
    root.mkdir(parents=True, exist_ok=False)
    env = {k: v for k, v in os.environ.items()
           if k != "VK_INSTANCE_LAYERS" and
           not k.startswith(("VISION_", "OC_", "CORONA_VISION_", "REBLUR_"))}
    libpath = "PATH" if os.name == "nt" else "LD_LIBRARY_PATH"
    env[libpath] = os.pathsep.join([str(exe.parent), *(str(p.resolve()) for p in args.runtime), env.get(libpath, "")])
    env["OC_SOFTWARE_TRACE"] = "0"
    result = {
        "exe": str(exe),
        "exe_sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
        "rounds": args.rounds, "samples": args.samples, "warmup": args.warmup,
        "timing": "CPU wall time including stream synchronization, excluding capture",
        "modes": {},
    }
    for mode in (("pt", "rt") if args.mode == "both" else [args.mode]):
        cache = root / mode / "cache"
        rounds = []
        result["modes"][mode] = {"rounds": rounds}
        for i in range(1, args.rounds + 1):
            folder = root / mode / str(i)
            folder.mkdir(parents=True)
            log = folder / "run.log"
            cmd = [str(exe), str(folder), mode, str(args.warmup), str(args.samples), str(cache)]
            with log.open("wb") as out:
                status = subprocess.run(cmd, cwd=folder, env=env, stdout=out, stderr=subprocess.STDOUT)
            if status.returncode:
                raise RuntimeError(f"{mode} round {i} exited with {status.returncode}, see {log}")
            metrics = process(folder, root / mode / "1")
            markers = ("PathTracingIntegrator::compile begin", "ReSTIR GI active:",
                       "ReSTIR DI native route active:", "ReSTIR GI + ReSTIR DI + REBLUR active:",
                       "Reference GI unavailable", "RestirGI reference route active")
            with log.open(encoding="utf-8", errors="replace") as stream:
                metrics["route_log"] = [
                    line.split("] ", 1)[-1].strip() for line in stream
                    if any(marker in line for marker in markers)
                ]
            if mode == "rt":
                route = "\n".join(metrics["route_log"])
                for expected in ("ReSTIR DI native route active: mode=pairwise",
                                 "ReSTIR GI + ReSTIR DI + REBLUR active:"):
                    if expected not in route:
                        raise RuntimeError(f"Missing {expected} in {log}")
                if "Reference GI unavailable" in route:
                    raise RuntimeError(f"Unexpected fallback in {log}")
            rounds.append(metrics)
            medians = [entry["steady_median_ms"] for entry in rounds]
            result["modes"][mode]["observed_spread"] = {
                "steady_min_median_ms": min(medians),
                "steady_max_median_ms": max(medians),
                "max_component_drift_vs_round_1": max(
                    picture["vs_round_1"]["max_abs"] for entry in rounds
                    for picture in entry["pictures"].values()),
                "max_reset_component_drift": max(entry["reset_vs_first"]["max_abs"] for entry in rounds),
            }
            result["modes"][mode]["compiled_trace_kernels"] = trace_kernels(cache)
            (root / "summary.json").write_text(json.dumps(result, indent=2))
            print(f"{mode} round {i} median {metrics['steady_median_ms']:.3f} ms, "
                  f"P95 {metrics['steady_p95_ms']:.3f} ms", flush=True)


if __name__ == "__main__":
    main()
