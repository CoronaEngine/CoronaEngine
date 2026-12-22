"""Measure the seven Mechanics cases in fresh Windows runtime directories."""
import argparse
import json
import os
from pathlib import Path
import shutil
from contextlib import contextmanager
from tempfile import TemporaryDirectory

from benchmark import check_standard, pair, read, read_report, run_host


@contextmanager
def fresh_runtime(build, parent):
    # Horizon locates its on-disk shader cache beside the executable.
    # Only stage the runtime files. Leave the user and driver caches intact.
    with TemporaryDirectory(dir=parent) as temp:
        runtime = Path(temp).resolve()
        shutil.copy2(build / "mechanics_baseline.exe", runtime)
        for dll in build.glob("*.dll"):
            shutil.copy2(dll, runtime)
        shutil.copytree(build / "slang", runtime / "slang")
        yield runtime


def cold_run(build, target):
    with fresh_runtime(build, target.parent) as runtime:
        run_host(runtime, target, "standard")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("baseline", "before", "after", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    for key in ("VK_INSTANCE_LAYERS", "CE_P0_GPU_OUTPUT"):
        os.environ.pop(key, None)
    reference = read_report(args.baseline)
    hot = read(args.out / "summary.json")
    dest = args.out.resolve() / "cold"
    dest.mkdir()
    metrics = {"suite_host_ms": {}, "pipeline_compile_ms": {}}
    for i in range(1, hot["rounds"] + 1):
        for label in (("before", "after") if i % 2 else ("after", "before")):
            folder = dest / f"{label}-{i}"
            print(folder.name, flush=True)
            cold_run(getattr(args, label), folder)
            report = check_standard(reference, folder / "result.json")
            if any(report[k] != v for k, v in hot["builds"][label].items()):
                raise ValueError(f"Different build at {folder}")
            rows = report["cases"].values()
            metrics["suite_host_ms"].setdefault(label, []).append(sum(r["host_total_ms"] for r in rows))
            metrics["pipeline_compile_ms"].setdefault(label, []).append(
                sum(r["profile"]["pipeline.compile"]["host_inclusive_ms"] for r in rows))
    result = {"builds": hot["builds"], "rounds": hot["rounds"],
              "metrics": {k: pair(v["before"], v["after"]) for k, v in metrics.items()}}
    (dest / "summary.json").write_text(json.dumps(result, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    print(json.dumps(result["metrics"], indent=2))


if __name__ == "__main__":
    main()
