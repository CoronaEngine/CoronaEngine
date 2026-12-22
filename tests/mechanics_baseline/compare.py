"""Compare two reports from the same Mechanics harness. Exit nonzero on regressions."""

import argparse
import json
import math
from pathlib import Path

CASES = {"skinning", "rigid", "broadphase", "solver", "floor", "resident_batch", "collision"}
EXTENDED = {"palettes", "resident_history", "constraints", "motion"}
COUNTERS = ("commits", "waits", "dispatches", "upload_bytes", "readback_bytes", "device_copy_bytes")


def read_report(path):
    report = json.loads(path.read_text(encoding="utf-8"))
    if report["schema"] != 1 or report["complete"] is not True or report["passed"] is not True:
        raise ValueError(f"{path} is incompatible, incomplete or failed")
    expected = EXTENDED if report.get("suite") == "extended" else CASES
    if set(report["cases"]) != expected:
        raise ValueError(f"{path} has unexpected cases")
    for name, row in report["cases"].items():
        if row["passed"] is not True or not row["profile"] or not row["outputs"]:
            raise ValueError(f"{path} has invalid results for {name}")
        if not math.isfinite(row["host_total_ms"]) or row["host_total_ms"] < 0:
            raise ValueError(f"{path} has invalid timing for {name}")
        for stage in row["profile"].values():
            for key in COUNTERS:
                if type(stage[key]) is not int or stage[key] < 0:
                    raise ValueError(f"{path} has invalid {key} in {name}")
        totals = {key: sum(stage[key] for stage in row["profile"].values()) for key in COUNTERS}
        if totals["commits"] != row["outputs"]["submissions"]:
            raise ValueError(f"{path} has inconsistent submission counters in {name}")
        for key in ("commits", "waits", "dispatches", "readback_bytes"):
            if not totals[key]:
                raise ValueError(f"{path} has no {key} recorded in {name}")
    return report


def compare_outputs(expected, actual, label, errors):
    if type(expected) is not type(actual):
        errors.append(f"{label} changed type")
    elif isinstance(expected, dict):
        if expected.keys() != actual.keys():
            errors.append(f"{label} changed keys")
        for key in sorted(expected.keys() & actual.keys()):
            compare_outputs(expected[key], actual[key], f"{label}.{key}", errors)
    elif isinstance(expected, list):
        if len(expected) != len(actual):
            errors.append(f"{label} changed length")
        for i, (a, b) in enumerate(zip(expected, actual)):
            compare_outputs(a, b, f"{label}[{i}]", errors)
    elif isinstance(expected, float):
        if (not math.isfinite(expected) or not math.isfinite(actual)
                or abs(expected - actual) > 2e-5 * (1 + abs(expected))):
            errors.append(f"{label} changed from {expected} to {actual}")
    elif expected != actual:
        errors.append(f"{label} changed from {expected} to {actual}")


def compare(reference, candidate):
    errors = []
    result = {"errors": errors, "cases": {}}
    for role, data in (("reference", reference), ("candidate", candidate)):
        result[role] = {key: data[key] for key in ("engine", "horizon", "config")}
    result["same_config"] = reference["config"] == candidate["config"]
    if reference["cases"].keys() != candidate["cases"].keys():
        raise ValueError("Cannot compare different Mechanics suites")
    for name in sorted(reference["cases"]):
        old, new = reference["cases"][name], candidate["cases"][name]
        compare_outputs(old["outputs"], new["outputs"], name, errors)
        delta = {"host_total_ms": new["host_total_ms"] - old["host_total_ms"]}
        for metric in COUNTERS:
            before, after = (sum(stage[metric] for stage in row["profile"].values())
                             for row in (old, new))
            delta[metric] = after - before
            if after > before:
                errors.append(f"{name}.{metric} increased from {before} to {after}")
        if new["profile"].keys() != old["profile"].keys():
            errors.append(f"{name} changed profile stages")
        result["cases"][name] = delta
    result["passed"] = not errors
    return result


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("reference", type=Path)
    args.add_argument("candidate", type=Path)
    paths = args.parse_args()
    try:
        result = compare(read_report(paths.reference), read_report(paths.candidate))
    except (OSError, ValueError, TypeError, KeyError, AttributeError) as exc:
        result = {"passed": False, "errors": [str(exc)]}
    print(json.dumps(result, indent=2, sort_keys=True))
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
