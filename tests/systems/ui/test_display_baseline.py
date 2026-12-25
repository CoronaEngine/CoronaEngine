"""Verify the GPU regression comparison without a GPU or a running browser."""
import importlib.util
from pathlib import Path
import struct

import pytest


def load_compare():
    path = Path(__file__).resolve().parents[2] / "integration/display_baseline.py"
    spec = importlib.util.spec_from_file_location("display_baseline", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.compare


compare = load_compare()
SUMMARY = dict(width=1, height=1, encoded=0, uploads=1, composites=3, presents=3)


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
