"""Only the geometry owner touches GeometryStorage slots.

Scene state reaches consumers through GeometrySceneSnapshot, and writes go through
GeometryCommandChannel; a cross-thread `try_acquire_write` on a geometry slot would put two
writers on data the DAG owns. No UI translation unit reads a slot any more: the animation-player
control surface that used to be the one exception lived in the deleted editor layer.
"""

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
UI = ROOT / "src" / "host" / "ui"

WRITE = re.compile(r"geometry_storage\(\)[\s\S]{0,120}?try_acquire_write")
READ = re.compile(r"geometry_storage\(\)[\s\S]{0,120}?try_acquire_read")


def sources():
    return sorted(UI.rglob("*.cpp"))


def test_the_ui_layer_never_writes_a_geometry_slot():
    offenders = [path.name for path in sources() if WRITE.search(path.read_text(encoding="utf-8"))]
    assert not offenders, (
        f"these UI files write GeometryStorage from outside the DAG: {offenders}; "
        f"enqueue a GeometryCommand instead")


def test_the_ui_layer_never_reads_a_geometry_slot():
    readers = [path.name for path in sources() if READ.search(path.read_text(encoding="utf-8"))]
    assert not readers, f"unexpected GeometryStorage readers: {readers}. Read GeometrySceneSnapshot instead."
