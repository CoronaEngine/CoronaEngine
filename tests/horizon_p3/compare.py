"""Replay a production renderer and compare every captured artifact to the P0 run."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def outputs(kind):
    if kind == "ui":
        # Compare the browser rasterization before the UI image for each panel.
        return [f"{color}-{scale}x.{ext}" for scale in (1, 2) for color in ("red", "blue")
                for ext in ("bgra8", "rgba16f")]
    files = [f"{case}.{ext}" for case in ("no_ui", "flat", "stereo", "moved", "disabled")
             for ext in ("rgba16f", "png")]
    files += [f"{case}_overlay.rgba16f" for case in ("flat", "stereo", "moved")]
    return files + ["stereo_warped.rgba16f"]


def compare(kind, reference, actual):
    if actual.resolve() == reference.resolve():
        raise ValueError("Capture and frozen P0 paths must be different")
    report = {"reference": str(reference), "files": {}, "passed": True}
    for name in outputs(kind):
        old = (reference / name).read_bytes()
        new = (actual / name).read_bytes()
        if not old:
            raise ValueError(f"Empty P0 capture: {name}")
        equal = old == new
        info = {"bytes": len(new), "sha256": hashlib.sha256(new).hexdigest(), "identical": equal}
        if not equal:
            info["reference_sha256"] = hashlib.sha256(old).hexdigest()
            info["first_different_byte"] = next((i for i, (a, b) in enumerate(zip(old, new)) if a != b),
                                                min(len(old), len(new)))
            report["passed"] = False
            print(f"{name} differs from P0 at byte {info['first_different_byte']}")
        report["files"][name] = info
    metadata = "metrics.json" if kind == "ui" else "frames.json"
    original = json.loads((reference / metadata).read_text(encoding="utf-8"))
    captured = json.loads((actual / metadata).read_text(encoding="utf-8"))
    report["metadata_identical"] = original == captured
    if not report["metadata_identical"]:
        print(f"{metadata} differs from P0")
        report["passed"] = False
    (actual / "comparison.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return report["passed"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind", choices=("ui", "optics"))
    parser.add_argument("executable", type=Path)
    parser.add_argument("reference", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--layer-dir", type=Path, help="Use P0's Windows timestamp layer on a separate run")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    # Keep each run, including a failing one. Never accept stale output files.
    run = Path(tempfile.mkdtemp(prefix=args.kind + "-", dir=args.output)).resolve()
    print(f"Capturing {args.kind} into {run}", flush=True)
    program = args.executable.resolve(strict=True)
    if args.layer_dir:
        sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "horizon_baseline/timing"))
        import gpu_time
        counters = gpu_time.run(program.parent, run / "timing", "generic", [program, run],
                                layer_dir=args.layer_dir)
        print(f"GPU sum {counters['gpu_command_buffers']['sum_us']} us, "
              f"{counters['submissions']} submissions, {counters['host_vkWaitSemaphores']['count']} waits")
    else:
        subprocess.run([program, run], cwd=program.parent, check=True)
    if not compare(args.kind, args.reference, run):
        return 1
    print(f"{len(outputs(args.kind))} files and metrics identical to P0")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
