"""The UI service turns editor signals into project files.

The project service is faked at the state level, like the blueprint service
tests: ui_service only reads the root from the open project.
"""
import hashlib
import json
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "embedded_python"))

import project_service  # noqa: E402
import signals  # noqa: E402
import ui_service  # noqa: E402
from errors import BridgeError  # noqa: E402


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
                    "text": "目标：寻找长老狼", "bindSlot": "目标",
                },
                {
                    "id": "w-btn", "type": "button", "name": "继续",
                    "rect": {"x": 860, "y": 600, "w": 200, "h": 56},
                    "style": {"background": "#7dd3fc", "color": "#0b1116",
                              "fontSize": 24, "fontWeight": 600, "borderRadius": 8},
                    "text": "继续", "action": "menu.close",
                },
            ],
        }],
    }


@pytest.fixture
def project(tmp_path, monkeypatch):
    root = tmp_path / "proj"
    root.mkdir()
    monkeypatch.setattr(project_service, "_project", {
        "root": root, "scene": 1, "cameras": [], "active": None,
        "parsed": {"scene": {"id": "scene-1"}},
    })
    return root


def test_signals_are_registered():
    assert {"ui.load", "ui.render", "ui.save"} <= set(signals.names())


def test_load_reports_missing_files(project):
    got = ui_service.load_document()
    assert got["document"] is None
    assert got["exists"] is False
    assert got["unmanaged"] is False
    assert got["page_stale"] is False
    assert got["project_url"].startswith("file:///")
    assert got["project_url"].endswith("/")


def test_save_round_trips_and_stores_page_hash(project):
    result = ui_service.save_document({"document": _document()})
    assert result["saved"] is True
    page = project / "ui" / "index.html"
    assert result["sha256"] == hashlib.sha256(page.read_bytes()).hexdigest()
    on_disk = json.loads((project / "ui" / "ui.json").read_text(encoding="utf-8"))
    assert on_disk["generated"] == {"file": "index.html", "sha256": result["sha256"]}
    loaded = ui_service.load_document()
    assert loaded["exists"] is True
    assert loaded["page_stale"] is False
    assert "generated" not in loaded["document"]
    assert loaded["document"] == _document()


def test_unmanaged_page_requires_confirmation(project):
    ui = project / "ui"
    ui.mkdir()
    (ui / "index.html").write_text("<p>hand written</p>", encoding="utf-8")
    before = (ui / "index.html").read_bytes()
    refused = ui_service.save_document({"document": _document()})
    assert refused == {
        "saved": False, "requires_overwrite": True, "reason": "unmanaged_page",
    }
    assert (ui / "index.html").read_bytes() == before
    assert ui_service.save_document(
        {"document": _document(), "overwrite_page": True})["saved"] is True


def test_external_page_edit_requires_confirmation(project):
    ui_service.save_document({"document": _document()})
    page = project / "ui" / "index.html"
    page.write_text("<p>changed outside</p>", encoding="utf-8")
    refused = ui_service.save_document({"document": _document()})
    assert refused["requires_overwrite"] is True
    assert refused["reason"] == "page_modified"
    assert ui_service.save_document(
        {"document": _document(), "overwrite_page": True})["saved"] is True


def test_missing_page_regenerates(project):
    ui_service.save_document({"document": _document()})
    (project / "ui" / "index.html").unlink()
    assert ui_service.load_document()["page_stale"] is True
    assert ui_service.save_document({"document": _document()})["saved"] is True


def test_missing_generated_metadata_does_not_crash(project):
    ui_service.save_document({"document": _document()})
    document_path = project / "ui" / "ui.json"
    on_disk = json.loads(document_path.read_text(encoding="utf-8"))
    on_disk.pop("generated")
    document_path.write_text(json.dumps(on_disk), encoding="utf-8")
    loaded = ui_service.load_document()
    assert loaded["page_stale"] is True
    refused = ui_service.save_document({"document": _document()})
    assert refused["requires_overwrite"] is True
    assert refused["reason"] == "page_modified"
    assert ui_service.save_document(
        {"document": _document(), "overwrite_page": True})["saved"] is True


def test_no_project_refuses_all_signals(monkeypatch):
    monkeypatch.setattr(project_service, "_project", None)
    for call in (
        lambda: ui_service.load_document(),
        lambda: ui_service.render_document({"document": _document()}),
        lambda: ui_service.save_document({"document": _document()}),
    ):
        with pytest.raises(BridgeError) as error:
            call()
        assert error.value.code == "NO_ACTIVE_PROJECT"


def test_no_project_is_reported_before_payload_validation(monkeypatch):
    monkeypatch.setattr(project_service, "_project", None)
    calls = (
        lambda: ui_service.render_document("not an object"),
        lambda: ui_service.render_document({"document": {"format": "other"}}),
        lambda: ui_service.save_document({"overwrite_page": "yes"}),
        lambda: ui_service.save_document({"document": {"format": "other"}}),
    )
    for call in calls:
        with pytest.raises(BridgeError) as error:
            call()
        assert error.value.code == "NO_ACTIVE_PROJECT"


def test_load_reports_unreadable_page_as_file_operation_failure(project, monkeypatch):
    ui_service.save_document({"document": _document()})

    def fail_read(self):
        raise OSError("permission denied")

    monkeypatch.setattr(Path, "read_bytes", fail_read)
    with pytest.raises(BridgeError) as error:
        ui_service.load_document()
    assert error.value.code == "FILE_OPERATION_FAILED"


def test_invalid_document_reports_the_path_and_writes_nothing(project):
    document = _document()
    document["resolution"]["width"] = 10
    with pytest.raises(BridgeError) as error:
        ui_service.save_document({"document": document})
    assert error.value.code == "INVALID_ARGUMENT"
    assert error.value.details == {"path": "resolution.width"}
    assert not (project / "ui").exists()


def test_render_preview_does_not_write(project):
    result = ui_service.render_document({"document": _document(), "preview": True})
    assert "corona-ui-preview-mock" in result["html"]
    assert '<base href="' in result["html"]
    assert not (project / "ui").exists()


def test_corrupt_document_is_refused_without_touching_files(project):
    ui = project / "ui"
    ui.mkdir()
    document_path = ui / "ui.json"
    page_path = ui / "index.html"
    document_path.write_text("{not json", encoding="utf-8")
    page_path.write_text("<p>page</p>", encoding="utf-8")
    with pytest.raises(BridgeError) as error:
        ui_service.load_document()
    assert error.value.code == "INVALID_ARGUMENT"
    with pytest.raises(BridgeError) as error:
        ui_service.save_document({"document": _document()})
    assert error.value.code == "INVALID_ARGUMENT"
    assert document_path.read_text(encoding="utf-8") == "{not json"
    assert page_path.read_text(encoding="utf-8") == "<p>page</p>"


def test_save_reports_write_failure(project, monkeypatch):
    def fail(path, content):
        raise OSError("disk is full")

    monkeypatch.setattr(ui_service, "atomic_replace", fail)
    with pytest.raises(BridgeError) as error:
        ui_service.save_document({"document": _document()})
    assert error.value.code == "SAVE_FAILED"


@pytest.mark.parametrize("payload, path", [
    ({"document": _document(), "overwrite_page": "yes"}, "overwrite_page"),
    ({"document": _document(), "preview": "yes"}, "preview"),
])
def test_boolean_flags_are_validated(project, payload, path):
    call = (ui_service.render_document if "preview" in payload
            else ui_service.save_document)
    with pytest.raises(BridgeError) as error:
        call(payload)
    assert error.value.code == "INVALID_ARGUMENT"
    assert error.value.details == {"path": path}
