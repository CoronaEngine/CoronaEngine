"""Check P7 Windows CTest registration and execution against the P0 shared SDK."""
import argparse
import json
from pathlib import Path
import xml.etree.ElementTree as ET

FOCUS = {
    "VisionShaderBindingTests", "VisionSharedDisplayTests", "VisionHotfixRendererTests",
    "VisionReblurEdslTests", "VisionReSTIREstimatorTests", "PreparedComputeLifetimeTests",
    "GpuSubmissionBatchTests", "UiMultiSurfaceSmoke", "UiSurfaceFormatPolicyTests",
    "PublishedImageTests",
}
SDK = {"SdkInstalledPackageSmoke", "SdkSharedExports", "SdkCApiTests", "SdkCApiLayoutTests"}


def inventory(path):
    data = json.loads(path.read_text(encoding="utf-8-sig"))
    if data.get("kind") != "ctestInfo" or data["version"]["major"] != 1 or not data["tests"]:
        raise ValueError(f"{path}: expected non-empty ctest --show-only=json-v1 output")
    names = set()
    for test in data["tests"]:
        name = test["name"]
        if not name or name in names:
            raise ValueError(f"{path}: invalid or duplicate test {name!r}")
        names.add(name)
    return names


def registration(baseline, core, shared):
    # P0 used a shared SDK. Compare the shared tree directly to catch a test
    # lost in that configuration even if it still exists in the static tree.
    missing = {
        "removed_from_shared": sorted(baseline - shared),
        "focus_not_registered": sorted(FOCUS - core),
        "sdk_not_registered": sorted(SDK - shared),
        "outside_execution_plan": sorted(shared - core - SDK),
    }
    return {
        "baseline": len(baseline), "core": len(core), "shared": len(shared),
        "unique": len(core | shared), "added_in_shared": sorted(shared - baseline),
        "core_only": sorted(core - shared), "shared_only": sorted(shared - core),
        **missing, "passed": not any(missing.values()),
    }


def execution(paths, expected):
    """Allow disjoint shards, but never let a duplicate hide a skipped or failed test."""
    ran, skipped, failed = set(), {}, {}
    for path in paths:
        suite = ET.parse(path).getroot()
        cases = suite.findall("testcase")
        if suite.tag != "testsuite" or not cases or int(suite.attrib["tests"]) != len(cases):
            raise ValueError(f"{path}: empty or incomplete CTest JUnit report")
        prior_issues = len(skipped) + len(failed)
        for case in cases:
            name, status = case.attrib["name"], case.attrib["status"]
            if not name or name in ran:
                raise ValueError(f"{path}: invalid or duplicate result {name!r}")
            ran.add(name)
            error = case.find("failure")
            if error is None:
                error = case.find("error")
            skip = case.find("skipped")
            if error is not None:
                failed[name] = error.get("message") or status
            elif skip is not None:
                skipped[name] = skip.get("message") or status
            elif status in ("notrun", "disabled"):
                skipped[name] = status
            elif status != "run":
                failed[name] = status
        reported_issues = sum(int(suite.get(k, "0")) for k in ("failures", "errors", "disabled", "skipped"))
        if reported_issues and len(skipped) + len(failed) == prior_issues:
            raise ValueError(f"{path}: inconsistent CTest JUnit counters")
    return {
        "reports": [str(path) for path in paths],
        "expected": len(expected), "successful": len(ran - failed.keys() - skipped.keys()),
        "missing": sorted(expected - ran), "unexpected": sorted(ran - expected),
        "skipped": skipped, "failed": failed, "passed": expected == ran and not failed and not skipped,
    }


def confirm_rerun(first, paths):
    """Keep the initial report intact. Only accept a complete, explicit rerun
    of the failing/skipped group. Registration problems cannot be retried.
    """
    required = set(first["skipped"]) | set(first["failed"])
    if not required or first["missing"] or first["unexpected"]:
        raise ValueError("A rerun requires complete initial coverage with failures or skips")
    second = execution(paths, required)
    return {"initial": first, "rerun": second, "passed": second["passed"]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("baseline", "inventory", "shared-inventory"):
        parser.add_argument("--" + name, type=Path, required=True, help="CTest inventory JSON")
    parser.add_argument("--inventory-only", action="store_true", help="Check registration only")
    for name in ("focus", "all", "shared"):
        parser.add_argument("--" + name, nargs="+", type=Path, help="CTest JUnit XML file(s)")
    parser.add_argument("--rerun-all-issues", nargs="+", type=Path,
                        help="Separate results for exactly the failures and skips in --all")
    parser.add_argument("--output", type=Path, help="Also save the JSON report to this file")
    args = parser.parse_args()
    reports = (args.focus, args.all, args.shared)
    if (args.inventory_only and (any(reports) or args.rerun_all_issues)) or (not args.inventory_only and not all(reports)):
        parser.error("pass either --inventory-only or all of --focus, --all and --shared")
    try:
        core, shared = inventory(args.inventory), inventory(args.shared_inventory)
        result = {"registration": registration(inventory(args.baseline), core, shared)}
        if not args.inventory_only:
            result["focus"] = execution(args.focus, FOCUS)
            result["all"] = execution(args.all, core)
            if args.rerun_all_issues:
                result["all"] = confirm_rerun(result["all"], args.rerun_all_issues)
            result["shared"] = execution(args.shared, SDK)
        result["passed"] = all(group["passed"] for group in result.values())
        result["inventory_only"] = args.inventory_only
    except (OSError, ValueError, KeyError, AttributeError, TypeError, ET.ParseError) as exc:
        result = {"passed": False, "error": str(exc)}
    report = json.dumps(result, indent=2, ensure_ascii=False)
    if args.output:
        args.output.write_text(report + "\n", encoding="utf-8")
    print(report)
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
