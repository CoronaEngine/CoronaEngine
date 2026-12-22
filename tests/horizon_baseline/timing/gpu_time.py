"""Profile the Horizon VkSubmitInfo2 path using a child-process-only explicit layer."""
import argparse
import csv
import datetime
import json
import os
import statistics
import subprocess
from collections import Counter
from pathlib import Path

DEFAULT_LAYER_DIR = Path(__file__).resolve().parent / "layer"
LAYER = "VK_LAYER_CE_p0_timestamp"
TEXT = {"gpu", "status"}
FLOATS = {"period_ns", "gpu_ns"}


def read_rows(out, kind):
    records = []
    for file in sorted(out.glob(f"device-*-{kind}.csv")):
        with file.open(encoding="utf-8", newline="") as stream:
            for row in csv.DictReader(stream):
                for key, value in row.items():
                    if key not in TEXT:
                        row[key] = (float(value) if key in FLOATS else int(value)) if value else None
                records.append(row)
    return records


def describe(row_ns):
    samples = [v / 1000 for v in row_ns if v is not None]
    if not samples:
        return {"count": 0}
    return dict(count=len(samples), median_us=statistics.median(samples), min_us=min(samples),
                max_us=max(samples), sum_us=sum(samples))


def summarize(out):
    rows = sorted(read_rows(out, "submissions"), key=lambda r: r["submit"])
    waits = read_rows(out, "waits")
    if not rows:
        raise ValueError("No vkQueueSubmit2 submissions were captured. Check program.log and layer selection.")
    if [r["submit"] for r in rows] != list(range(1, len(rows) + 1)):
        raise ValueError("Missing or duplicate submission numbers")
    if not any(r["gpu_ns"] is not None for r in rows):
        raise ValueError("No valid timestamp pairs")
    summary = {
        "devices": {r["device"]: {key: r[key] for key in ("gpu", "vendor_id", "driver_version", "period_ns", "host_reset")}
                    for r in rows},
        "submissions": len(rows),
        "gpu_status": Counter(r["status"] for r in rows),
        "draws": sum(r["draws"] for r in rows),
        "dispatches": sum(r["dispatches"] for r in rows),
        "host_vkQueueSubmit2": describe(r["host_submit_ns"] for r in rows),
        "host_vkWaitSemaphores": describe(r["host_wait_ns"] for r in waits),
        "host_wait_results": Counter(r["result"] for r in waits),
        "gpu_command_buffers": describe(r["gpu_ns"] for r in rows),
        "groups": {},
    }
    for name, group in (
        ("graphics", [r for r in rows if r["draws"]]),
        ("compute", [r for r in rows if r["dispatches"] and not r["draws"]]),
        ("other", [r for r in rows if not (r["draws"] or r["dispatches"])]),
    ):
        if group:
            summary["groups"][name] = {
                "submissions": len(group), "gpu_status": Counter(r["status"] for r in group),
                "gpu_command_buffers": describe(r["gpu_ns"] for r in group),
                "host_vkQueueSubmit2": describe(r["host_submit_ns"] for r in group)}
    return rows, summary


def offscreen(out, reference, rows):
    # baseline.cpp issues one texture upload, one warmup frame, five measured
    # frames and five image readbacks. Select by workload and validate the order.
    graphics = [r for r in rows if r["draws"]]
    if (len(rows) != 12 or [r["submit"] for r in graphics] != list(range(2, 8))
            or any((r["draws"], r["dispatches"]) != (1, 5) for r in graphics)
            or sum(r["dispatches"] for r in rows) != 30):
        raise ValueError("Unexpected frame workload. Revisit frame mapping in gpu_time.py.")
    replay = graphics[1:]
    stages = ("ui.rgba16f", "warp.rgba16f", "optics.rgba16f", "display_linear.rgba16f",
              "display_srgb.rgba16f", "screenshot.rgba8")
    for name in stages:
        if (out / "results" / name).read_bytes() != (reference / name).read_bytes():
            raise ValueError(f"{name} differs from the uninstrumented reference")
    return {
        "warmup_gpu_us": graphics[0]["gpu_ns"] / 1000,
        "measured_submissions": [r["submit"] for r in replay],
        "gpu_us": [r["gpu_ns"] / 1000 for r in replay],
        "gpu": describe(r["gpu_ns"] for r in replay),
        "host_vkQueueSubmit2": describe(r["host_submit_ns"] for r in replay),
        "identical_raw_outputs": list(stages),
    }


def mechanics(out, cwd, rows):
    report = json.loads((out / "result.json").read_text(encoding="utf-8"))
    if report["complete"] is not True or report["passed"] is not True:
        raise ValueError("Mechanics assertions failed")
    reference = json.loads((cwd / "result.json").read_text(encoding="utf-8"))
    if not reference["complete"] or not reference["passed"]:
        raise ValueError("Uninstrumented reference is incomplete")
    # main.cpp runs these cases serially. Check per-case actual submissions and direct
    # dispatch counts against engine-side metrics before attributing GPU samples.
    cases = {}
    start = 0
    for name in ("skinning", "rigid", "broadphase", "solver", "floor", "resident_batch", "collision"):
        case = report["cases"][name]
        if not case["passed"] or case["outputs"] != reference["cases"][name]["outputs"]:
            raise ValueError(f"Mechanics case {name} differs from uninstrumented run")
        count = case["outputs"]["submissions"]
        group = rows[start:start + count]
        dispatches = sum(stage["dispatches"] for stage in case["profile"].values())
        if len(group) != count or sum(r["dispatches"] for r in group) != dispatches:
            raise ValueError(f"Unexpected submission or dispatch count in {name}")
        cases[name] = {
            "submissions": count, "first_submit": start + 1, "dispatches": dispatches,
            "gpu": describe(r["gpu_ns"] for r in group),
            "host_vkQueueSubmit2": describe(r["host_submit_ns"] for r in group),
        }
        start += count
    if start != len(rows):
        raise ValueError("Unexpected extra Vulkan submissions")
    return {"cases": cases, "identical_case_outputs": True, "engine": report["engine"], "horizon": report["horizon"]}


def build_metadata(cwd):
    cache = cwd / "CMakeCache.txt"
    if not cache.exists():
        return {}
    fields = {}
    for line in cache.read_text(encoding="utf-8").splitlines():
        key, _, value = line.partition("=")
        if key.startswith("CMAKE_BUILD_TYPE:"):
            fields["configuration"] = value
        elif key.startswith("Horizon_DIR:"):
            # The SDK package places stamp.json next to the installation prefix.
            stamp = (Path(value) / "../../../../stamp.json").resolve()
            if stamp.is_file():
                fields["horizon"] = json.loads(stamp.read_text(encoding="utf-8"))["source"]["head"]
    return fields


def run(cwd, out, kind, command, validate=False, layer_dir=DEFAULT_LAYER_DIR, reference=None):
    layer_dir = Path(layer_dir).resolve()
    for file in ("VkLayer_ce_p0_timestamp.json", "p0_timestamp.dll"):
        if not (layer_dir / file).is_file():
            raise FileNotFoundError(f"{file} missing from {layer_dir}. Build the layer or pass --layer-dir.")
    cwd, out = Path(cwd).resolve(), Path(out).resolve()
    out.mkdir(parents=True, exist_ok=False)
    if kind == "offscreen":
        reference = Path(reference).resolve() if reference else cwd / "results"
        results = out / "results"
        results.mkdir()
        for name in ("background.rgba16f", "texture.rgba8"):
            (results / name).write_bytes((reference / name).read_bytes())
        command = [*(command or [cwd / "horizon_baseline.exe"]), results]
    elif kind == "mechanics":
        command = [cwd / "mechanics_baseline.exe", out / "result.json"]
    if not command:
        raise ValueError("Provide a program after --")
    program = [str(arg).replace("{out}", str(out)) for arg in command]
    layer_path = str(layer_dir)
    layers = LAYER
    if validate:
        layer_path += os.pathsep + str(Path(os.environ["VULKAN_SDK"]) / "Bin")
        layers += os.pathsep + "VK_LAYER_KHRONOS_validation"
    env = dict(os.environ, VK_LAYER_PATH=layer_path, VK_INSTANCE_LAYERS=layers, CE_P0_GPU_OUTPUT=str(out))
    data = {"schema": 1, "kind": kind, "build": build_metadata(cwd), "cwd": str(cwd), "program": program, "layers": layers,
            "start_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(), "passed": False}
    try:
        with (out / "program.log").open("wb") as log:
            job = subprocess.run(program, cwd=cwd, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=300)
        data["exit_code"] = job.returncode
        job.check_returncode()
        rows, summary = summarize(out)
        data.update(summary)
        if any(r["status"] != "ok" for r in rows):
            raise ValueError("At least one command buffer has unavailable timestamps")
        if kind == "offscreen":
            data[kind] = offscreen(out, reference, rows)
            data["reference"] = str(reference)
        elif kind == "mechanics":
            data[kind] = mechanics(out, cwd, rows)
        if validate:
            text = (out / "program.log").read_text(encoding="utf-8", errors="replace")
            if "VUID-" in text or "Validation Error" in text:
                raise ValueError("Vulkan validation errors in program.log")
        data["passed"] = True
    except Exception as error:
        data["error"] = str(error)
        raise
    finally:
        (out / "summary.json").write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cwd", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path, help="Fresh absolute output directory")
    parser.add_argument("--layer-dir", type=Path, default=DEFAULT_LAYER_DIR, help="Built DLL and manifest directory")
    parser.add_argument("--kind", choices=("generic", "offscreen", "mechanics"), default="generic")
    parser.add_argument("--validate", action="store_true", help="Also load the local SDK validation layer")
    parser.add_argument("--reference", type=Path, help="Frozen offscreen input and output directory")
    parser.add_argument("command", nargs=argparse.REMAINDER, help="-- PROGRAM ARGS, use {out} for output path")
    args = parser.parse_args()
    if not args.out.is_absolute():
        parser.error("--out must be absolute")
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if args.kind == "mechanics" and command:
        parser.error("--kind mechanics does not accept a command")
    if args.kind != "offscreen" and args.reference:
        parser.error("--reference requires --kind offscreen")
    data = run(args.cwd, args.out, args.kind, command, args.validate, args.layer_dir, args.reference)
    print(json.dumps(data, indent=2))


if __name__ == "__main__":
    main()
