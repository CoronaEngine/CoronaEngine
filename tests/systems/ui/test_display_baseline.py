"""Verify the GPU regression comparison without a GPU or a running browser."""
import importlib.util
import json
from pathlib import Path
import struct
import subprocess
import sys

import pytest


def load_baseline():
    path = Path(__file__).resolve().parents[2] / "integration/display_baseline.py"
    spec = importlib.util.spec_from_file_location("display_baseline", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


baseline = load_baseline()
compare = baseline.compare
SUMMARY = dict(width=1, height=1, encoded=0, uploads=1, composites=3, presents=3)


def fake_smoke(monkeypatch, ends=(3000000, 4500000), pixels=bytes(8)):
    def run(args, *, env, **kwargs):
        assert env["CORONA_RUN_GPU_SMOKE"] == "1"
        Path(env["CORONA_DISPLAY_CAPTURE"]).write_bytes(pixels)
        text = ("17: DisplayCapture start_ns=1000000 width=1 height=1 encoded=0 "
                "uploads=1 composites=3 presents=2\n")
        text += "".join(f"17: DisplayPresent end_ns={end}\n" for end in ends)
        return subprocess.CompletedProcess(args, 0, stdout=text.encode())

    monkeypatch.setattr(subprocess, "run", run)


def test_capture_distinguishes_composites_and_successful_presents(monkeypatch, tmp_path):
    fake_smoke(monkeypatch)
    result = baseline.capture("build", tmp_path, "Release", "cpu-html", 0)
    assert result == {**SUMMARY, "presents": 2, "first_ms": 2.0, "intervals_ms": [1.5]}


@pytest.mark.parametrize("ends,pixels", [
    ((3000000,), bytes(8)),
    ((3000000, 2000000), bytes(8)),
    ((3000000, 4500000), bytes(6)),
])
def test_capture_requires_complete_ordered_samples(monkeypatch, tmp_path, ends, pixels):
    fake_smoke(monkeypatch, ends, pixels)
    with pytest.raises(RuntimeError, match="inconsistent Display capture"):
        baseline.capture("build", tmp_path, "Release", "cpu-html", 0)


def test_reference_requires_matching_measurements(monkeypatch, tmp_path, capsys):
    fake_smoke(monkeypatch)
    ref, out = tmp_path / "ref", tmp_path / "out"
    args = ["display_baseline.py", "build", str(ref), "--repeat", "1"]
    monkeypatch.setattr(sys, "argv", args)
    baseline.main()
    monkeypatch.setattr(sys, "argv", [*args[:2], str(out), "--reference", str(ref), "--repeat", "1"])
    baseline.main()
    summary = json.loads((out / "summary.json").read_text())
    assert summary["cpu-html"][0]["max_ulp"] == 0
    summary.pop("measurement")
    (ref / "summary.json").write_text(json.dumps(summary))
    with pytest.raises(SystemExit, match="2"):
        baseline.main()
    assert "Incompatible Display reference" in capsys.readouterr().err


@pytest.mark.parametrize("key", SUMMARY)
def test_changed_dimensions_format_or_work_count_is_a_regression(tmp_path, key):
    with pytest.raises(ValueError, match=key):
        compare(tmp_path, tmp_path, "test", 1, {**SUMMARY, key: SUMMARY[key] + 1}, SUMMARY)


def test_all_channels_and_two_ulp_tolerance(tmp_path):
    ref = tmp_path / "test-0.rgba16f"
    new = tmp_path / "test-1.rgba16f"
    ref.write_bytes(struct.pack("<4H", 0, 0x3800, 0, 0x3C00))
    new.write_bytes(ref.read_bytes())
    assert compare(tmp_path, tmp_path, "test", 1, SUMMARY, SUMMARY) == 0
    new.write_bytes(struct.pack("<4H", 0, 0x37FE, 1, 0x3C00))
    assert compare(tmp_path, tmp_path, "test", 1, SUMMARY, SUMMARY) == 2
    new.write_bytes(struct.pack("<4H", 0, 0x3800, 0, 0x3BFD))
    with pytest.raises(ValueError, match="3 ULP"):
        compare(tmp_path, tmp_path, "test", 1, SUMMARY, SUMMARY)
    new.write_bytes(ref.read_bytes()[:-2])
    with pytest.raises(ValueError):
        compare(tmp_path, tmp_path, "test", 1, SUMMARY, SUMMARY)
