"""Run with python -m unittest discover -s tests/horizon_baseline."""
import json
from pathlib import Path
import tempfile
import unittest
import xml.etree.ElementTree as ET

import audit_ctest as audit


class AuditTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def junit(self, name, names, status="run"):
        suite = ET.Element("testsuite", tests=str(len(names)))
        for test in sorted(names):
            ET.SubElement(suite, "testcase", name=test, status=status)
        path = self.root / name
        ET.ElementTree(suite).write(path)
        return path

    def test_original_shared_names_must_remain_in_shared(self):
        old = audit.FOCUS | audit.SDK | {"Original"}
        core = audit.FOCUS | {"Original", "Added"}
        self.assertTrue(audit.registration(old, core, old)["passed"])
        removed = audit.registration(old, core, old - {"Original"})
        self.assertEqual(removed["removed_from_shared"], ["Original"])
        self.assertFalse(removed["passed"])
        self.assertFalse(audit.registration(old, core, old | {"ExtraShared"})["passed"])

    def test_inventory_rejects_incomplete_or_duplicate_names(self):
        path = self.root / "inventory.json"
        for names in ([], ["A", "A"]):
            path.write_text(json.dumps({"kind": "ctestInfo", "version": {"major": 1},
                                        "tests": [{"name": n} for n in names]}), encoding="utf-8-sig")
            with self.assertRaises(ValueError):
                audit.inventory(path)

    def test_focus_requires_all_ten(self):
        self.assertEqual(len(audit.FOCUS), 10)
        missing = {"UiMultiSurfaceSmoke"}
        first = self.junit("first.xml", audit.FOCUS - missing)
        last = self.junit("last.xml", missing)
        result = audit.execution([first], audit.FOCUS)
        self.assertFalse(result["passed"])
        self.assertEqual(result["missing"], sorted(missing))
        self.assertTrue(audit.execution([first, last], audit.FOCUS)["passed"])
        self.assertFalse(audit.execution([first, last], missing)["passed"])
        with self.assertRaises(ValueError):
            audit.execution([first, last, last], audit.FOCUS)

    def test_skips_failures_and_disabled_are_not_successes(self):
        report = self.root / "results.xml"
        report.write_text(
            '<testsuite tests="4" failures="1" skipped="1" disabled="1">'
            '<testcase name="UiMultiSurfaceSmoke" status="notrun"><skipped message="SKIP_RETURN_CODE=77"/></testcase>'
            '<testcase name="B" status="fail"><failure message="timeout"/></testcase>'
            '<testcase name="C" status="disabled"/><testcase name="D" status="run"/></testsuite>',
            encoding="utf-8")
        result = audit.execution([report], {"UiMultiSurfaceSmoke", "B", "C", "D"})
        self.assertEqual(result["skipped"], {"UiMultiSurfaceSmoke": "SKIP_RETURN_CODE=77", "C": "disabled"})
        self.assertEqual(result["failed"], {"B": "timeout"})
        self.assertEqual(result["successful"], 1)
        self.assertFalse(result["passed"])

    def test_explicit_rerun_must_cover_exactly_the_issues(self):
        first = audit.execution([self.junit("passed.xml", {"A"}),
                                 self.junit("skipped.xml", {"B", "C"}, status="notrun")],
                                {"A", "B", "C"})
        report = audit.confirm_rerun(first, [self.junit("ok.xml", {"B", "C"})])
        self.assertTrue(report["passed"])
        self.assertFalse(report["initial"]["passed"])
        for names in ({"B"}, {"A", "B", "C"}):
            self.assertFalse(audit.confirm_rerun(first, [self.junit("bad.xml", names)])["passed"])
        with self.assertRaises(ValueError):
            audit.confirm_rerun(dict(first, missing=["D"]), [self.junit("ok.xml", {"B", "C"})])

    def test_malformed_report_or_status_cannot_pass(self):
        path = self.junit("unknown.xml", {"A"}, status="unknown")
        self.assertFalse(audit.execution([path], {"A"})["passed"])
        for attr in ('tests="2"', 'tests="1" failures="1"'):
            path.write_text(f'<testsuite {attr}><testcase name="A" status="run"/></testsuite>', encoding="utf-8")
            with self.assertRaises(ValueError):
                audit.execution([path], {"A"})


if __name__ == "__main__":
    unittest.main()
