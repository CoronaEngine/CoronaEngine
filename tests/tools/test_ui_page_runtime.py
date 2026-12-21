"""Execute the generated UI page runtime and preview mock under Node.

The HTML generator is Python; its inline JavaScript is still production code.
These tests run the generated script in a minimal sandbox so a broken HUD
fallback or mock notification cannot pass on string assertions alone.
"""
import json
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import ui_codegen  # noqa: E402

HARNESS = Path(__file__).with_name("ui_runtime_harness.mjs")
NODE = shutil.which("node")

pytestmark = pytest.mark.skipif(NODE is None, reason="node is required for generated UI runtime tests")


def _document():
    return {
        "format": "corona.ui/1",
        "resolution": {"width": 1920, "height": 1080},
        "screens": [{
            "id": "s-hud",
            "name": "HUD",
            "visibleWhen": "always",
            "widgets": [
                {
                    "id": "w-text", "type": "text", "name": "目标",
                    "rect": {"x": 44, "y": 44, "w": 480, "h": 40},
                    "style": {"color": "#f2f5f8", "fontSize": 24,
                              "fontWeight": 600, "textAlign": "left"},
                    "text": "字面文本",
                    "bindSlot": "目标",
                },
                {
                    "id": "w-btn", "type": "button", "name": "继续",
                    "rect": {"x": 860, "y": 600, "w": 200, "h": 56},
                    "style": {"background": "#7dd3fc", "color": "#0b1116",
                              "fontSize": 24, "fontWeight": 600, "borderRadius": 8},
                    "text": "继续",
                    "action": "menu.close",
                },
            ],
        }],
    }


def _run(mode, html, extra=None):
    args = [NODE, str(HARNESS), mode]
    if extra is not None:
        args.append(json.dumps(extra, ensure_ascii=False))
    completed = subprocess.run(
        args,
        input=html,
        text=True,
        encoding="utf-8",
        capture_output=True,
        cwd=str(ROOT),
        check=False,
    )
    assert completed.returncode == 0, completed.stderr
    return json.loads(completed.stdout.strip().splitlines()[-1])


def test_hud_slot_value_and_missing_slot_fallback():
    result = _run(
        "runtime",
        ui_codegen.compile_document(_document()),
        {"slots": [{"slot": "目标", "text": "字面文本"}]},
    )
    assert result["afterPresent"] == "运行时文本"
    assert result["afterAbsent"] == "字面文本"


def test_runtime_survives_malformed_result_json():
    result = _run(
        "runtime",
        ui_codegen.compile_document(_document()),
        {"slots": [{"slot": "目标", "text": "字面文本"}], "malformedFirst": True},
    )
    assert result["beforeRecovery"] == "字面文本"
    assert result["afterRecovery"] == "恢复文本"
    assert any("parse" in warning.lower() for warning in result["warnings"])


def test_preview_mock_notifies_its_parent_on_menu_action():
    result = _run(
        "mock",
        ui_codegen.compile_document(
            _document(), preview=True, base_url="file:///D:/project/ui/"),
    )
    assert {
        "type": "corona-ui-preview-info",
        "ui": True,
        "state": "playing",
    } in result["messages"]
    assert result["results"][0]["id"] == 1
    assert result["results"][0]["ok"] is True
