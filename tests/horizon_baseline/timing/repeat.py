"""Capture three serial GPU timing rounds and rotate project order."""
import argparse
import csv
import json
import statistics
from pathlib import Path

from gpu_time import DEFAULT_LAYER_DIR, run


def write_report(out, projects, results):
    data = {"passed": True, "projects": {}, "unit": "us"}
    all_devices = []
    table = []
    for name, (cwd, kind) in projects.items():
        runs = results[name]
        build = runs[0]["build"]
        if build.get("configuration") != "Release" or any(r["build"] != build for r in runs):
            raise ValueError(f"{cwd} must use one Release build throughout")
        stats = {"horizon": build.get("horizon"), "runs": []}
        data["projects"][name] = stats
        for index, sample in enumerate(runs, 1):
            all_devices.append(sample["devices"])
            metrics = sample["offscreen"] if kind == "offscreen" else sample
            gpu = metrics["gpu"] if kind == "offscreen" else metrics["gpu_command_buffers"]
            row = {
                "project": name, "round": index, "submissions": sample["submissions"],
                "dispatches": sample["dispatches"], "draws": sample["draws"],
                "selected": gpu["count"], "gpu_median_us": gpu["median_us"], "gpu_sum_us": gpu["sum_us"],
                "host_vkQueueSubmit2_median_us": metrics["host_vkQueueSubmit2"]["median_us"],
                "host_vkQueueSubmit2_sum_us": metrics["host_vkQueueSubmit2"]["sum_us"],
            }
            table.append(row)
            stats["runs"].append(row)
        for key in ("gpu_median_us", "gpu_sum_us", "host_vkQueueSubmit2_median_us", "host_vkQueueSubmit2_sum_us"):
            stats["median_of_rounds_" + key] = statistics.median(row[key] for row in stats["runs"])
        if kind == "mechanics":
            stats["case_gpu_sums_us"] = {}
            for case in runs[0]["mechanics"]["cases"]:
                values = [r["mechanics"]["cases"][case]["gpu"]["sum_us"] for r in runs]
                stats["case_gpu_sums_us"][case] = {"runs": values, "median": statistics.median(values)}
        else:
            values = [t for sample in runs for t in sample["offscreen"]["gpu_us"]]
            stats["pooled_gpu_median_us"] = statistics.median(values)
            stats["pooled_range_us"] = [min(values), max(values)]
    if any(device != all_devices[0] for device in all_devices):
        raise ValueError("Device selection changed across rounds")
    data["devices"] = all_devices[0]
    for index in range(1, 4):
        before = out / f"p0-offscreen/run{index}/results"
        after = out / f"p1-offscreen/run{index}/results"
        for name in results["p0-offscreen"][0]["offscreen"]["identical_raw_outputs"]:
            if (before / name).read_bytes() != (after / name).read_bytes():
                raise ValueError(f"Different profiled outputs in {name} on run {index}")
    data["offscreen_raw_equal"] = True
    with (out / "rounds.csv").open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=table[0].keys())
        writer.writeheader()
        writer.writerows(table)
    (out / "summary.json").write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    print(out / "summary.json")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", type=Path, required=True)
    parser.add_argument("--candidate", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--layer-dir", type=Path, default=DEFAULT_LAYER_DIR)
    parser.add_argument("--summarize-existing", action="store_true")
    args = parser.parse_args()
    if not args.out.is_absolute():
        parser.error("An absolute output directory is required")
    projects = {
        "p0-offscreen": (args.base.resolve() / "offscreen", "offscreen"),
        "p1-offscreen": (args.candidate.resolve() / "offscreen", "offscreen"),
        "p0-mechanics": (args.base.resolve() / "mechanics", "mechanics"),
    }
    if not args.summarize_existing:
        args.out.mkdir(parents=True, exist_ok=False)
    results = {name: [] for name in projects}
    names = list(projects)
    for index in range(3):
        for name in names[index:] + names[:index]:
            print(f"Round {index + 1}: {name}", flush=True)
            cwd, kind = projects[name]
            out = args.out / name / f"run{index + 1}"
            if args.summarize_existing:
                sample = json.loads((out / "summary.json").read_text(encoding="utf-8"))
                if not sample["passed"] or sample["kind"] != kind or Path(sample["cwd"]) != cwd:
                    raise ValueError(f"Incompatible sample {out}")
            else:
                sample = run(cwd, out, kind, [], layer_dir=args.layer_dir)
            results[name].append(sample)
    write_report(args.out, projects, results)


if __name__ == "__main__":
    main()
