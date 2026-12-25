"""Summarize captured CORONA_GPU_AUDIT=1 stderr as JSON.

All durations are host times in nanoseconds. Counts include failed calls.
For each timing distribution, pN is the nearest-rank observed sample.
"""

from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from collections.abc import Iterable
import json
from pathlib import Path
import re


_RECORD = re.compile(
    r"\[GpuAudit\] ts_ns=-?\d+ tid=(\d+) dag=([01]) system=(.*?) phase=(.*?) "
    r"op=(\w+) queue=\d+ result=(-?\d+) host_ns=(\d+) bytes=(\d+)"
)
_FRAME = re.compile(
    r"\[UiFrame\] ts_ns=(-?\d+) op=(\w+) slot=(\d+) generation=(\d+) seq=(\d+)"
)


def _timings(samples: list[int]) -> dict[str, int]:
    samples.sort()
    return {
        "count": len(samples),
        "total": sum(samples),
        **{f"p{p}": samples[(len(samples) * p - 1) // 100] for p in (50, 95, 99)},
    }


def summarize(lines: Iterable[str]) -> dict:
    counts = Counter()
    off_dag = Counter()
    results = Counter()
    timings = defaultdict(list)
    sources = defaultdict(Counter)
    malformed = 0
    uploaded = 0
    frame_counts = Counter()
    live = {}
    awaiting_present = {}
    peak_live = 0
    for line in lines:
        if "[UiFrame]" in line:
            frame = _FRAME.search(line)
            if not frame:
                malformed += 1
                continue
            stamp, stage, slot, generation, sequence = frame.groups()
            frame_counts[stage] += 1
            key = (slot, generation, sequence)
            if stage == "publish":
                live[key] = int(stamp)
                peak_live = max(peak_live, len(live))
            elif key in live and stage in ("dag_receive", "dag_upload", "legacy_upload", "release"):
                timings[f"publish_to_{stage}"].append(int(stamp) - live[key])
                if stage == "release":
                    del live[key]
            # The upload owns a staging copy. Its CPU lease may end before
            # present, and multiple scene frames may reuse the same texture.
            if stage == "dag_upload":
                awaiting_present[slot] = (key, int(stamp), live.get(key))
            elif stage == "present" and slot in awaiting_present:
                uploaded_key, upload_ns, publish_ns = awaiting_present[slot]
                if key == uploaded_key:
                    timings["dag_upload_to_present"].append(int(stamp) - upload_ns)
                    if publish_ns is not None:
                        timings["publish_to_present"].append(int(stamp) - publish_ns)
                    del awaiting_present[slot]
            continue
        if "[GpuAudit]" not in line:
            continue
        match = _RECORD.search(line)
        if not match:
            malformed += 1
            continue
        tid, dag, system, phase, op, result, ns, size = match.groups()
        counts[op] += 1
        source = sources[int(tid), bool(int(dag)), system, phase]
        source[op] += 1
        if op in ("submit", "present") and dag == "0":
            off_dag[op] += 1
        if op in ("tick", "submit", "present", "wait", "acquire"):
            timings[op].append(int(ns))
            source[f"{op}_ns"] += int(ns)
        if result != "0":
            results[f"{op}/{result}"] += 1
        if op == "ui_upload":
            uploaded += int(size)
            source["bytes"] += int(size)
    return {
        "counts": counts,
        "off_dag": off_dag,
        "nonzero_results": results,
        "malformed": malformed,
        "ui_upload_bytes": uploaded,
        "ui_frames": {"counts": frame_counts, "peak_live": peak_live, "live_at_end": len(live)},
        "host_ns": {op: _timings(times) for op, times in timings.items()},
        "sources": [
            {"tid": tid, "dag": dag, "system": system, "phase": phase, "counts": values}
            for (tid, dag, system, phase), values in sorted(sources.items())
        ],
    }


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    args = parser.parse_args()
    with args.log.open(encoding="utf-8", errors="replace") as source:
        summary = summarize(source)
    if not summary["counts"]:
        parser.error("no usable [GpuAudit] records found in stderr capture")
    print(json.dumps(summary, indent=2))
