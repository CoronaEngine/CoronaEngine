"""Only the geometry owner touches GeometryStorage slots.

Scene state reaches consumers through GeometrySceneSnapshot, and writes go through
GeometryCommandChannel; a cross-thread `try_acquire_write` on a geometry slot would put two
writers on data the DAG owns. No UI translation unit reads a slot any more: the animation-player
control surface that used to be the one exception lived in the deleted editor layer.
"""

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
UI = ROOT / "src" / "systems" / "ui"

# file name -> why this read is allowed
ALLOWED_READS = {}

WRITE = re.compile(r"geometry_storage\(\)[\s\S]{0,120}?try_acquire_write")
READ = re.compile(r"geometry_storage\(\)[\s\S]{0,120}?try_acquire_read")


def sources():
    return sorted(UI.rglob("*.cpp"))


def test_the_ui_layer_never_writes_a_geometry_slot():
    offenders = [path.name for path in sources() if WRITE.search(path.read_text(encoding="utf-8"))]
    assert not offenders, (
        f"these UI files write GeometryStorage from outside the DAG: {offenders}; "
        f"enqueue a GeometryCommand instead")


def test_geometry_reads_are_the_documented_exception_only():
    readers = {path.name for path in sources() if READ.search(path.read_text(encoding="utf-8"))}
    assert readers == set(ALLOWED_READS), (
        f"unexpected GeometryStorage readers: {sorted(readers - set(ALLOWED_READS))}; "
        f"read GeometrySceneSnapshot instead, or justify an exception here")


def test_the_exception_is_still_real():
    # Growing this set needs a reason above; an empty set is the current, verified state.
    assert set(ALLOWED_READS) == set()
