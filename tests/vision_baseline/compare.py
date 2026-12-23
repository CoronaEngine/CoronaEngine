"""Compare a pair of Vision captures without mixing CPU and GPU time domains."""
import argparse
import csv
import json
import math
import statistics
from pathlib import Path

from run import difference


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def distributions(old, new):
    a, b = statistics.median(old), statistics.median(new)
    return {"before": old, "after": new, "before_median": a, "after_median": b,
            "change_pct": 100 * (b / a - 1) if a else None}


def captures(folder):
    data = read(folder / "frames.json")
    inputs = ("integrator", "sampler", "seed", "denoiser", "accumulation", "stable_planes",
              "width", "height", "dt", "warmup", "samples", "motion_frames", "software_trace",
              "sky", "sun", "sun_position", "format", "integrator_settings")
    config = {k: data[k] for k in inputs}
    config["receiver"] = (folder / "receiver.obj").read_bytes()
    sequence = ("index", "sample", "reset", "camera_x", "forward_x", "capture_bytes")
    records = [tuple(f[k] for k in sequence) for f in data["frames"]]
    images = {f["image"]: folder / f["image"] for f in data["frames"] if "image" in f}
    if len(records) != data["warmup"] + data["samples"] + data["motion_frames"] + 3:
        raise ValueError(f"Incomplete frame sequence in {folder}")
    if len(images) != data["motion_frames"] + 5 or any(
            p.stat().st_size != data["width"] * data["height"] * 16 for p in images.values()):
        raise ValueError(f"Incomplete RGBA32F capture in {folder}")
    return config, records, images


def steady_gpu_ms(folder, summary):
    """Sum command buffer durations in each stationary frame of this single-device probe."""
    data = read(folder / "images/frames.json")
    start = data["warmup"]
    frames = data["frames"][start - 1:start + data["samples"]]
    files = list(folder.glob("device-*-submissions.csv"))
    if len(files) != 1 or start < 2:
        raise ValueError(f"Expected one GPU and a capture-free warmup boundary in {folder}")
    with files[0].open(newline="") as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != summary["submissions"] or any(
            int(row["submit"]) != i or row["status"] != "ok" for i, row in enumerate(rows, 1)):
        raise ValueError(f"Missing or disordered timestamp records in {folder}")
    elapsed, pattern = [], None
    for previous, current in zip(frames, frames[1:]):
        begin, end = previous["last_submission_serial"], current["last_submission_serial"]
        if previous["capture_bytes"] or not 0 <= begin < end <= len(rows):
            raise ValueError(f"Invalid frame boundary for {current['index']} in {folder}")
        commands = rows[begin:end]
        counts = tuple(int(row["dispatches"]) for row in commands)
        if not counts[-1] or (pattern is not None and counts != pattern):
            raise ValueError(f"Unexpected steady dispatch sequence for {current['index']} in {folder}")
        pattern = counts
        elapsed.append(sum(int(row["gpu_ns"]) for row in commands) / 1e6)
    return elapsed


def image_differences(before, after):
    return {k: {**difference(p, after[k]), "identical": p.read_bytes() == after[k].read_bytes()}
            for k, p in before.items()}


def compare(old_root, new_root, mode, gpu, rt_control=None):
    runs = []
    pictures = []
    for root in (old_root, new_root):
        # Frozen P0 has separate run.py outputs, one per integrator.
        base = root / f"vision-{mode}" if (root / f"vision-{mode}").is_dir() else root
        summary = read(base / "summary.json")
        stats = summary["modes"][mode]
        if set(stats["compiled_trace_kernels"]) != {"OC_RAY_QUERY"}:
            raise ValueError(f"Expected hardware RayQuery at {base}")
        rounds = stats["rounds"]
        if len(rounds) != summary["rounds"] or len(rounds) < 3:
            raise ValueError(f"Need at least three complete rounds in {base}")
        runs.append(rounds)
        for i, record in enumerate(rounds, 1):
            if record["reset_vs_first"]["max_abs"] != 0:
                raise ValueError(f"History reset mismatch in {base}, round {i}")
            config, sequence, images = captures(base / mode / str(i))
            if not pictures and i == 1:
                expected = config, sequence, images.keys()
            if expected != (config, sequence, images.keys()):
                raise ValueError(f"Unmatched frame inputs or sample sequence at {base}, round {i}")
            if i == 1:
                pictures.append(images)
            elif any(p.read_bytes() != pictures[-1][k].read_bytes() for k, p in images.items()):
                raise ValueError(f"Unstable frames at {base}, round {i}")
    result = {key: distributions(*([r[key] for r in run] for run in runs)) for key in (
        "steady_median_ms", "steady_p95_ms", "max_sampled_allocation_bytes",
        "steady_median_serial_delta", "capture_bytes")}
    for key in ("setup_ms", "first_frame_ms"):
        result[f"cold_{key}"] = distributions(*([run[0][key]] for run in runs))
        result[f"warm_{key}"] = distributions(*([r[key] for r in run[1:]] for run in runs))
    result["images"] = image_differences(*pictures)
    if mode == "rt" and rt_control:
        config, sequence, images = captures(rt_control)
        if expected != (config, sequence, images.keys()):
            raise ValueError(f"Control input does not match: {rt_control}")
        result["control_vs_after"] = image_differences(images, pictures[1])
        result["before_vs_control"] = image_differences(pictures[0], images)
    if gpu:
        samples, steady = [], []
        for root, reference in zip((old_root, new_root), pictures):
            folder = root / f"gpu-vision-{mode}"
            data = read(folder / "summary.json")
            if not data["passed"] or data["gpu_status"] != {"ok": data["submissions"]}:
                raise ValueError(f"Missing timestamp data at {folder}")
            config, sequence, images = captures(folder / "images")
            if expected != (config, sequence, images.keys()) or any(
                    p.read_bytes() != reference[k].read_bytes() for k, p in images.items()):
                raise ValueError(f"Instrumentation changed output at {folder}")
            samples.append(data)
            steady.append(steady_gpu_ms(folder, data))
        for key in ("devices", "layers"):
            if samples[0][key] != samples[1][key]:
                raise ValueError(f"Unmatched GPU instrumentation: {key}")
        for key in ("dispatches", "submissions"):
            result[key] = distributions(*([s[key]] for s in samples))
        result["gpu_command_buffers_sum_ms"] = distributions(
            *([s["gpu_command_buffers"]["sum_us"] / 1000] for s in samples))
        result["host_waits"] = distributions(*([s["host_vkWaitSemaphores"]["count"]] for s in samples))
        result["host_wait_sum_ms"] = distributions(
            *([s["host_vkWaitSemaphores"]["sum_us"] / 1000] for s in samples))
        result["steady_gpu_sum_median_ms"] = distributions(*([statistics.median(s)] for s in steady))
        result["steady_gpu_sum_p95_ms"] = distributions(
            *([sorted(s)[math.ceil(.95 * len(s)) - 1]] for s in steady))
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--gpu", action="store_true", help="Also check the P0 timestamp-layer captures")
    parser.add_argument("--rt-control", type=Path, help="A single additional ReSTIR capture for image comparison")
    args = parser.parse_args()
    print(json.dumps({m: compare(args.before, args.after, m, args.gpu, args.rt_control) for m in ("pt", "rt")},
                     indent=2, allow_nan=False))
