"""Identify slow vkCreateComputePipelines calls in one Vision timestamp run."""
import argparse
import csv
import json
from pathlib import Path
import re


def module_id(path):
    value = 14695981039346656037
    data = path.read_bytes()
    for byte in data:
        value = ((value ^ byte) * 1099511628211) & 0xffffffffffffffff
    return len(data), value


def summarize(folder, cache):
    names = dict(re.findall(r"task function (kernel__\w+) (.*?) generated start",
                            (folder / "program.log").read_text(encoding="utf-8", errors="replace")))
    modules = {}
    for path in (cache / "slang_cache").glob("*.spv"):
        kernel = re.match(r"kernel__[0-9a-f]+", path.name)
        name = names.get(kernel.group(), path.name) if kernel else path.name
        modules.setdefault(module_id(path), set()).add(name)
    calls = []
    for file in folder.glob("device-*-pipelines.csv"):
        with file.open(newline="") as stream:
            for row in csv.DictReader(stream):
                if int(row["result"]) != 0:
                    raise RuntimeError(f"Failed Vulkan pipeline creation in {file}")
                key = int(row["spv_bytes"]), int(row["fnv64"])
                calls.append({"names": sorted(modules.get(key, ())), "count": int(row["count"]),
                              "bytes": key[0], "creation_ms": int(row["host_create_ns"]) / 1e6})
    if not any(c["names"] for c in calls):
        raise ValueError("No matching modules. Check the layer build and shader cache.")
    return sorted(calls, key=lambda c: c["creation_ms"], reverse=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="Output of gpu_time.py")
    parser.add_argument("cache", type=Path, help="ShaderFiles directory passed to the Vision probe")
    args = parser.parse_args()
    print(json.dumps(summarize(args.folder, args.cache), indent=2))
