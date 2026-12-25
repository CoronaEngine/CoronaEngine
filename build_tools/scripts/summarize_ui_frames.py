"""Summarize one CORONA_UI_FRAME_TRACE=1 stderr capture as JSON.

Times are host nanoseconds. Percentiles use the nearest-rank sample.
"""

from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from collections.abc import Iterable
import json
from pathlib import Path
import re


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
    timings = defaultdict(list)
    malformed = 0
    live = {}
    awaiting_present = {}
    peak_live = 0
    for line in lines:
        if "[UiFrame]" not in line:
            continue
        frame = _FRAME.search(line)
        if not frame:
            malformed += 1
            continue
        stamp, stage, slot, generation, sequence = frame.groups()
        now = int(stamp)
        counts[stage] += 1
        key = (slot, generation, sequence)
        if stage == "publish":
            live[key] = now
            peak_live = max(peak_live, len(live))
        elif key in live and stage in ("dag_receive", "dag_upload", "release"):
            timings[f"publish_to_{stage}"].append(now - live[key])
            if stage == "release":
                del live[key]
        # The CPU lease can end before present. Each slot can show its latest
        # upload multiple times, but only the first matching present counts.
        if stage == "dag_upload":
            awaiting_present[slot] = (key, now, live.get(key))
        elif stage == "present" and slot in awaiting_present:
            uploaded_key, upload_ns, publish_ns = awaiting_present[slot]
            if key == uploaded_key:
                timings["dag_upload_to_present"].append(now - upload_ns)
                if publish_ns is not None:
                    timings["publish_to_present"].append(now - publish_ns)
                del awaiting_present[slot]
    return {
        "ui_frames": {"counts": counts, "peak_live": peak_live, "live_at_end": len(live)},
        "host_ns": {op: _timings(times) for op, times in timings.items()},
        "malformed": malformed,
    }


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    args = parser.parse_args()
    with args.log.open(encoding="utf-8", errors="replace") as source:
        summary = summarize(source)
    if not summary["ui_frames"]["counts"]:
        parser.error("no usable [UiFrame] records found in stderr capture")
    print(json.dumps(summary, indent=2))
