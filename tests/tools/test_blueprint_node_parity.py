"""The generator's node catalog must match the editor's canvas catalog.

``embedded_python/blueprint_nodes.json`` is a dump of
``CoronaEditor/.../blueprint/nodes/definitions.ts``. When a node is added or renamed on the
canvas, regenerate the JSON; this guard fails until someone does, so the two halves of the
blueprint vocabulary cannot drift silently.
"""
import re
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
DEFINITIONS = ROOT / "CoronaEditor/editor/Frontend/src/blueprint/nodes/definitions.ts"

sys.path.insert(0, str(ROOT / "embedded_python"))

import blueprint_codegen  # noqa: E402

NODE_LINE = re.compile(r"^\s{4}type: '([a-z_]+)',$", re.MULTILINE)


def test_catalog_matches_the_canvas_definitions():
    if not DEFINITIONS.is_file():
        pytest.skip("the editor checkout is missing; run `python build_tools/dev.py editor-sync`")
    types = set(NODE_LINE.findall(DEFINITIONS.read_text(encoding="utf-8")))
    assert types, "no node types parsed - did definitions.ts change shape?"
    missing = sorted(types - set(blueprint_codegen.CATALOG))
    extra = sorted(set(blueprint_codegen.CATALOG) - types)
    assert not missing and not extra, (
        "the generator node catalog drifted from the canvas definitions; regenerate "
        f"embedded_python/blueprint_nodes.json (missing={missing}, extra={extra})")
