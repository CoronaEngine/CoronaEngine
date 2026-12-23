"""Record three independent P0 histories and check every ReBLUR pass on two builds."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess


HISTORIES = (("rt", 2), ("pt", 2), ("rt", 10))
FRAMES = 12  # two warmup, two stationary, eight moving. The last history stays still.
INPUTS = (
    ("IN_DIFF_RADIANCE_HITDIST", "RGBA16_FLOAT"),
    ("IN_SPEC_RADIANCE_HITDIST", "RGBA16_FLOAT"),
    ("IN_NORMAL_ROUGHNESS", "R10G10B10A2_UNORM"),
    ("IN_VIEWZ", "R32_FLOAT"),
    ("IN_MV", "RGBA16_FLOAT"),
    ("IN_DISOCCLUSION_THRESHOLD_MIX", "R8_UNORM"),
)
SIGNALS = ("OUT_DIFF_RADIANCE_HITDIST.bin", "OUT_SPEC_RADIANCE_HITDIST.bin")


def run(exe, directory, args=(), **options):
    exe = exe.resolve(strict=True)
    directory.mkdir(parents=True)
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("VISION_", "OC_", "CORONA_VISION_", "REBLUR_"))}
    env.update(OC_SOFTWARE_TRACE="0", REBLUR_EDSL_SNAPSHOT_DIR=str(directory / "snap"))
    env.update({name: str(value) for name, value in options.items()})
    log = directory / "replay.log"
    with log.open("wb") as output:
        status = subprocess.run([exe, *args], cwd=directory, env=env, stdout=output, stderr=subprocess.STDOUT)
    text = log.read_text(encoding="utf-8", errors="replace")
    if status.returncode or "VUID-" in text or "Validation Error" in text:
        raise RuntimeError(f"{exe.name} failed or reported a validation error, see {log}")


def metadata(directory):
    records = [json.loads(line) for line in (directory / "metadata.jsonl").read_text().splitlines()]
    entries = {record["path"]: record for record in records}
    if not records or len(entries) != len(records):
        raise ValueError(f"Missing or overwritten snapshots in {directory}")
    return entries


def record(exe, directory, source):
    capture = directory / "capture"
    capture.mkdir(parents=True)
    histories = []
    for layer, (mode, samples) in enumerate(HISTORIES):
        folder = directory / f"scene{layer}"
        run(exe, folder, [folder, mode, "2", str(samples), folder / "cache"])
        snap = folder / "snap"
        settings = snap / "settings_layout.json"
        if layer == 0:
            shutil.copyfile(settings, capture / settings.name)
        elif settings.read_bytes() != (capture / settings.name).read_bytes():
            raise ValueError("NRD ABI changed during capture")
        histories.append(dict(plane=layer, original_layer=0, integrator=mode,
                              warmup=2, samples=samples, motion_frames=FRAMES - samples - 2))
        records = metadata(snap)
        for frame in range(FRAMES):
            target = capture / f"frame{frame:06d}" / f"plane{layer}"
            target.mkdir(parents=True)
            prefix = f"f{frame}_l0_p"
            for kind in ("common", "method"):
                shutil.copyfile(snap / f"{prefix}0.{kind}.bin", target / f"{kind}_settings.bin")
            for slot, (name, fmt) in enumerate(INPUTS):
                path = snap / f"{prefix}0_u{slot}.bin"
                info = records[path.name]
                shape = dict(format=fmt, width=info["width"], height=info["height"],
                             packed_row_pitch=info["rowBytes"], bytes=path.stat().st_size)
                shutil.copyfile(path, target / f"{name}.bin")
                (target / f"{name}.bin.json").write_text(json.dumps(shape))
            for slot, signal in enumerate(SIGNALS, start=2):
                path = snap / f"{prefix}8_u{slot}.bin"
                if records[path.name]["shader"] != "REBLUR_DiffuseSpecular_TemporalStabilization.cs":
                    raise ValueError("Unexpected NRD final pass")
                shutil.copyfile(path, target / signal)
    manifest = dict(schema=1, first_frame=0, last_frame=FRAMES - 1, frames=FRAMES,
                    source=source + " Vulkan ReBLUR, independent histories",
                    histories=histories, plane_execution_order=[2, 1, 0])
    (capture / "capture_complete.json").write_text(json.dumps(manifest, indent=2))


def compare(reference, candidate):
    if reference.samefile(candidate):
        raise ValueError("Compare results from two separate replay runs")
    reports = [json.loads((root / "output" / "packed_replay.json").read_text())
               for root in (reference, candidate)]
    for field in ("size", "input_fnv64", "frame_records", "plane_execution_order", "warmup", "frames"):
        if reports[0][field] != reports[1][field]:
            raise ValueError(f"Replays differ in {field}")
    for report in reports:
        if (report["validation_mode"] != "all_frames" or report["output_frame_count"] != FRAMES
                or report["frames"] != FRAMES or report["plane_execution_order"] != [2, 1, 0]
                or len(report["frame_records"]) != FRAMES or len(report["oracles"]) != 6
                or any(item["nonfinite_components"] or not item["valid_pixels"] for item in report["oracles"])):
            raise ValueError("Incomplete replay or no valid pixels")
    stages = {}
    differences = []

    def check(stage, relative, size=None):
        data = (reference / relative).read_bytes()
        if not data or (size is not None and size != len(data)):
            raise ValueError(f"Invalid snapshot size for {relative}")
        count = stages.setdefault(stage, dict(files=0, changed=0))
        count["files"] += 1
        if data != (candidate / relative).read_bytes():
            count["changed"] += 1
            differences.append(str(relative))

    entries = metadata(reference / "snap")
    # P0 Pack, ClassifyTiles, HitDistReconstruction, PrePass, TemporalAccumulation,
    # HistoryFix, Blur, PostBlur, TemporalStabilization. Each slot has its own file.
    slots = (6, 1, 2, 3, 7, 4, 3, 3, 6)
    if len(entries) != FRAMES * len(HISTORIES) * sum(slots) or entries != metadata(candidate / "snap"):
        raise ValueError("Pass schedule, binding or texture metadata changed")
    for frame in range(FRAMES):
        for layer in range(len(HISTORIES)):
            prefix = f"f{frame}_l{layer}_p"
            for index, outputs in enumerate(slots):
                if index:
                    check("constants", Path("snap") / f"{prefix}{index}.constants.bin")
                for slot in range(outputs):
                    name = f"{prefix}{index}_u{slot}.bin"
                    entry = entries[name]
                    check(entry["shader"], Path("snap") / name, entry["rowBytes"] * entry["height"])
            for signal in SIGNALS:
                check("final", Path("output") / f"frame{frame:06d}" / f"plane{layer}" / signal)
    return dict(input_fnv64=reports[0]["input_fnv64"], stages=stages, differences=differences,
                capture_mismatches=[report["mismatch_components"] for report in reports])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    capture = commands.add_parser("record")
    capture.add_argument("exe", type=Path, help="corona_vision_baseline with reblur_record.cmake")
    capture.add_argument("directory", type=Path)
    capture.add_argument("--source", required=True, help="Engine and Horizon revisions")
    playback = commands.add_parser("replay")
    playback.add_argument("exe", type=Path, help="corona_vision_reblur_replay")
    playback.add_argument("capture", type=Path)
    playback.add_argument("directory", type=Path)
    check = commands.add_parser("compare")
    check.add_argument("reference", type=Path)
    check.add_argument("candidate", type=Path)
    args = parser.parse_args()
    if args.command == "record":
        record(args.exe, args.directory.resolve(), args.source)
    elif args.command == "replay":
        path = args.directory.resolve()
        run(args.exe, path, REBLUR_REPLAY_CAPTURE_DIR=args.capture.resolve(strict=True),
            REBLUR_REPLAY_OUTPUT_DIR=path / "output", REBLUR_REPLAY_VALIDATE_OUTPUTS=1,
            REBLUR_REPLAY_WARMUP=2, REBLUR_REPLAY_FRAMES=FRAMES - 2, REBLUR_REPLAY_FRAME_PAUSE_MS=0)
    else:
        result = compare(args.reference, args.candidate)
        print(json.dumps(result, indent=2))
        if result["differences"] or any(result["capture_mismatches"]):
            raise SystemExit(1)


if __name__ == "__main__":
    main()
