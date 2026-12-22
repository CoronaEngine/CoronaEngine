"""Test first use and Slang builtin invalidation in an isolated Windows deployment."""
import argparse
import json
from pathlib import Path
import re

from benchmark import check_standard, read_report, run_host
from cold_start import fresh_runtime


def run(runtime, folder, ref):
    run_host(runtime, folder, "standard")
    result = check_standard(ref, folder / "result.json")
    log = (folder / "program.log").read_text(encoding="utf-8", errors="replace")
    events = re.findall(r"shader SPIR-V cache (hit|miss): (\w+\.spv)", log)
    keys = {key for _, key in events}
    misses = {key for event, key in events if event == "miss"}
    if not keys or any(token in log for token in ("VUID-", "Validation Error")):
        raise ValueError(f"Invalid run: {folder}")
    summary = {"keys": len(keys), "hits": len(events) - len(misses), "misses": len(misses),
               "host_ms": sum(c["host_total_ms"] for c in result["cases"].values())}
    print(folder.name, summary, flush=True)
    return keys, misses, summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("baseline", "build", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--require-embedded", action="store_true",
                        help="Require a fully covered target profile on first launch")
    args = parser.parse_args()
    ref = read_report(args.baseline)
    out = args.out.resolve()
    out.mkdir(parents=True)
    summary = {}
    with fresh_runtime(args.build.resolve(), out) as runtime:
        original, misses, summary["first"] = run(runtime, out / "first", ref)
        if args.require_embedded and misses:
            raise ValueError(f"Compile on first launch: {sorted(misses)}")
        if args.require_embedded:
            # Change only SPIR-V's generator identifier. The size and executable
            # instructions remain identical, so a size-only cache check fails.
            key = runtime / ".cache-horizon-edsl/slang_cache" / min(original)
            good = key.read_bytes()
            key.write_bytes(good[:8] + bytes([good[8] ^ 1]) + good[9:])
            repaired, misses, summary["repaired"] = run(runtime, out / "repaired", ref)
            if repaired != original or misses or key.read_bytes() != good:
                raise ValueError("Damaged bundled module was not restored on restart")
        builtin = runtime / "slang/slang_device_math.slang"
        with builtin.open("ab") as stream:
            stream.write(b"\n// Cache invalidation test\n")
        changed, misses, summary["changed"] = run(runtime, out / "changed", ref)
        if original & changed or changed != misses or len(changed) != len(original):
            raise ValueError("Stale module reused after changing a builtin")
        warm, misses, summary["repeat"] = run(runtime, out / "repeat", ref)
        if warm != changed or misses:
            raise ValueError("Recompiled an unchanged module")
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
