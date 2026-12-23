"""Alternate matched Mechanics builds. Keep uninstrumented host and GPU runs separate."""
import argparse
import json
import math
import os
from pathlib import Path
import statistics
import subprocess
import sys

from compare import CASES, COUNTERS, compare, read_report

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "horizon_baseline/timing"))
import gpu_time


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def totals(row):
    return {k: sum(s[k] for s in row["profile"].values()) for k in COUNTERS}


def check_standard(reference, path):
    report = read_report(path)
    result = compare(reference, report)
    if not result["passed"] or not result["same_config"]:
        raise ValueError(f"Baseline mismatch in {path}: {result['errors']}")
    return report


def check_steps(path, version):
    data = read(path)
    if not data["complete"] or not data["passed"] or data["suite"] != "steady":
        raise ValueError(f"Failed workload at {path}")
    if any(data[key] != version[key] for key in ("engine", "horizon", "config")):
        raise ValueError(f"Inconsistent build at {path}")
    row = data["cases"]["steps"]
    config = dict(row["outputs"])
    elapsed = config.pop("step_ms")
    if not row["passed"] or len(elapsed) != config["samples"] or not all(
            math.isfinite(t) and t > 0 for t in elapsed):
        raise ValueError(f"Invalid step measurements at {path}")
    return config, elapsed, totals(row)


def run_host(build, folder, mode):
    folder.mkdir(parents=True)
    cmd = [build / "mechanics_baseline.exe", folder / "result.json"]
    if mode == "steps":
        cmd.append("--steady")
    with (folder / "program.log").open("wb") as log:
        subprocess.run(cmd, cwd=build, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=300)


def measure(args):
    for key in ("VK_INSTANCE_LAYERS", "CE_P0_GPU_OUTPUT"):
        os.environ.pop(key, None)
    args.out.mkdir(parents=True, exist_ok=False)
    for i in range(1, args.rounds + 1):
        order = ("before", "after") if i % 2 else ("after", "before")
        for label in order:
            build = getattr(args, label).resolve()
            root = args.out / label / str(i)
            print(f"{label} round {i}", flush=True)
            run_host(build, root / "standard", "standard")
            run_host(build, root / "steps", "steps")
            gpu_time.run(build, root / "gpu", "mechanics", [], layer_dir=args.layer_dir)
            gpu_time.run(build, root / "gpu-steps", "generic",
                         [build / "mechanics_baseline.exe", "{out}/result.json", "--steady"],
                         layer_dir=args.layer_dir)


def pair(old, new):
    a, b = statistics.median(old), statistics.median(new)
    return {"before": old, "after": new, "before_median": a, "after_median": b,
            "change_pct": (b / a - 1) * 100 if a else None}


def summarize(baseline, out, rounds):
    ref = read_report(baseline)
    builds, metrics, expected, devices = {}, {}, None, None
    expected_pattern = None
    for label in ("before", "after"):
        for i in range(1, rounds + 1):
            root = out / label / str(i)
            host = check_standard(ref, root / "standard/result.json")
            build = {k: host[k] for k in ("engine", "horizon", "config")}
            if builds.setdefault(label, build) != build:
                raise ValueError(f"Build changed at {root}")
            if label == "before" and any(build[k] != ref[k] for k in build):
                raise ValueError("Rebuilt P0 does not match the frozen engine, Horizon and configuration")
            instrumented = check_standard(ref, root / "gpu/result.json")
            if any(instrumented[k] != build[k] for k in build):
                raise ValueError(f"GPU build mismatch at {root}")
            if any(host["cases"][k]["outputs"] != instrumented["cases"][k]["outputs"] for k in CASES):
                raise ValueError(f"Timestamp layer changed results at {root}")
            gpu, steps = (read(root / k / "summary.json") for k in ("gpu", "gpu-steps"))
            for summary in (gpu, steps):
                if devices is None:
                    devices = summary["devices"]
                if (not summary["passed"] or summary["devices"] != devices or len(devices) != 1 or
                        summary["gpu_status"] != {"ok": summary["submissions"]} or
                        summary["layers"] != gpu_time.LAYER):
                    raise ValueError(f"Unmatched or invalid GPU measurements at {root}")
            config, wall, counts = check_steps(root / "steps/result.json", build)
            params, _, measured = check_steps(root / "gpu-steps/result.json", build)
            if expected is None:
                expected = config, counts
            if expected != (config, counts) or expected != (params, measured):
                raise ValueError(f"Workload or counters changed at {root}")
            n = config["samples"]
            width, extra = divmod(counts["commits"], n)
            rows = gpu_time.read_rows(root / "gpu-steps", "submissions")
            if (extra or not width or len(rows) != steps["submissions"] or
                    len(rows) != (n + config["warmup"]) * width or
                    [r["submit"] for r in rows] != list(range(1, len(rows) + 1))):
                raise ValueError(f"Unexpected step submission count at {root}")
            # Mesh uploads are batched into the initial warmup submissions.
            # The step loop performs the last submission in the process.
            rows = rows[-n * width:]
            groups = [rows[j:j + width] for j in range(0, len(rows), width)]
            patterns = {tuple(r["dispatches"] for r in group) for group in groups}
            if len(patterns) != 1 or sum(next(iter(patterns))) * n != counts["dispatches"]:
                raise ValueError(f"Unexpected steady dispatch sequence at {root}")
            pattern = patterns.pop()
            if expected_pattern is None:
                expected_pattern = pattern
            if pattern != expected_pattern:
                raise ValueError(f"Dispatches changed between measurements at {root}")
            intervals = [sum(r["gpu_ns"] for r in g) / 1e6 for g in groups]
            values = {"suite_host_ms": sum(c["host_total_ms"] for c in host["cases"].values()),
                      "suite_gpu_ms": gpu["gpu_command_buffers"]["sum_us"] / 1000}
            for name in CASES:
                values[name + "_gpu_us"] = gpu["mechanics"]["cases"][name]["gpu"]["sum_us"]
            for name, series in (("step_host", wall), ("step_gpu", intervals)):
                values[name + "_median_ms"] = statistics.median(series)
                values[name + "_p95_ms"] = sorted(series)[math.ceil(n * .95) - 1]
            for key, value in values.items():
                metrics.setdefault(key, {"before": [], "after": []})[label].append(value)
    return {"builds": builds, "devices": devices, "rounds": rounds,
            "workload": expected[0], "dispatches_per_submission": expected_pattern,
            "measured_step_totals_per_round": expected[1],
            "metrics": {k: pair(v["before"], v["after"]) for k, v in sorted(metrics.items())}}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("baseline", "before", "after", "out", "layer-dir"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--summarize", action="store_true", help="Recheck an existing measurement directory")
    args = parser.parse_args()
    if args.rounds < 3:
        parser.error("Use at least three rounds")
    args.out = args.out.resolve()
    if not args.summarize:
        measure(args)
    result = summarize(args.baseline, args.out, args.rounds)
    (args.out / "summary.json").write_text(json.dumps(result, indent=2, allow_nan=False) + "\n",
                                          encoding="utf-8")
    print(json.dumps(result["metrics"], indent=2))
