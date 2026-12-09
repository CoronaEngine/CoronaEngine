"""The blueprint service turns editor signals into project files.

The project service is faked at the state level: ``_project`` is the only thing the
blueprint service reads, so the fixture installs one instead of building a scene.
"""
import json
import hashlib
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "embedded_python"))

import blueprint_service  # noqa: E402
import project_service  # noqa: E402
import signals  # noqa: E402
from archive.project import create_project  # noqa: E402
from errors import BridgeError  # noqa: E402


@pytest.fixture
def project(tmp_path, monkeypatch):
    root = tmp_path / "proj"
    create_project({"path": str(root), "name": "Blueprint"})
    monkeypatch.setattr(project_service, "_project", {
        "root": root, "scene": 1, "cameras": [], "active": None,
        "parsed": {"scene": {"id": "scene-1"}},
    })
    return root


def test_list_is_empty_before_any_blueprint_exists(project):
    assert blueprint_service.list_documents(1) == {"scene_id": "scene-1", "documents": []}


def test_get_unknown_id_is_refused(project):
    with pytest.raises(BridgeError) as error:
        blueprint_service.get_document(1, "bp-abc-123456")
    assert error.value.code == "BLUEPRINT_NOT_FOUND"


def test_ids_outside_the_pattern_are_refused(project):
    with pytest.raises(BridgeError) as error:
        blueprint_service.get_document(1, "../../project.json")
    assert error.value.code == "INVALID_ARGUMENT"


def test_scene_key_follows_the_open_project(project):
    assert project_service.scene_key(1) == "scene-1"
    assert project_service.scene_key(2) is None


def test_save_writes_the_graph_and_the_module(project):
    result = blueprint_service.save_document(1, {
        "id": "bp-abc-123456", "name": "蓝图 1",
        "graph": {"version": 1, "nodes": [], "edges": []}, "variables": [],
        "python": "HANDLERS = {'start': [], 'tick': [], 'key_down': [], 'key_up': []}\n"})
    assert result["source_stale"] is False
    folder = project / "blueprints"
    assert (folder / "bp-abc-123456.py").read_text(encoding="utf-8").startswith("HANDLERS")
    document = json.loads((folder / "bp-abc-123456.json").read_text(encoding="utf-8"))
    assert document["format"] == "corona.blueprint/1"
    assert document["scene"] == "scene-1"
    assert document["python"]["sha256"] == hashlib.sha256(
        (folder / "bp-abc-123456.py").read_bytes()).hexdigest()


def test_save_rejects_syntax_errors_without_writing(project):
    payload = {"id": "bp-abc-123456", "name": "蓝图 1",
               "graph": {"version": 1, "nodes": [], "edges": []}, "variables": [],
               "python": "def broken(:\n"}
    with pytest.raises(BridgeError) as error:
        blueprint_service.save_document(1, payload)
    assert error.value.code == "BLUEPRINT_SYNTAX_ERROR"
    assert error.value.details["line"] == 1
    assert not (project / "blueprints").exists()


def test_save_is_atomic_when_the_manifest_write_fails(monkeypatch, project):
    base = {"id": "bp-abc-123456", "name": "旧名字",
            "graph": {"version": 1, "nodes": [], "edges": []}, "variables": [],
            "python": "旧代码\n"}
    blueprint_service.save_document(1, base)
    import archive.portable as portable
    real_replace = portable.os.replace

    def replace(source, target):
        if str(target).endswith(".json"):
            raise OSError("disk full")
        return real_replace(source, target)

    monkeypatch.setattr(portable.os, "replace", replace)
    with pytest.raises(BridgeError) as error:
        blueprint_service.save_document(1, {**base, "name": "新名字", "python": "新代码\n"})
    assert error.value.code == "SAVE_FAILED"
    folder = project / "blueprints"
    assert json.loads((folder / "bp-abc-123456.json").read_text(encoding="utf-8"))["name"] == "旧名字"
    assert (folder / "bp-abc-123456.py").read_text(encoding="utf-8") == "新代码\n"


def test_failure_payload_carries_details():
    error = BridgeError("BLUEPRINT_SYNTAX_ERROR", "第 1 行", details={"line": 1})
    assert signals.failure_payload(error) == {"code": "BLUEPRINT_SYNTAX_ERROR",
                                              "message": "第 1 行", "details": {"line": 1}}


def _save(project, name="蓝图 1", python="x = 1\n"):
    return blueprint_service.save_document(1, {
        "id": "bp-abc-123456", "name": name,
        "graph": {"version": 1, "nodes": [], "edges": []}, "variables": [], "python": python})


def test_delete_removes_both_files(project):
    _save(project)
    assert blueprint_service.delete_document(1, "bp-abc-123456") == {"deleted": True}
    assert not (project / "blueprints" / "bp-abc-123456.json").exists()
    assert not (project / "blueprints" / "bp-abc-123456.py").exists()


def test_delete_of_a_missing_document_reports_false(project):
    assert blueprint_service.delete_document(1, "bp-abc-123456") == {"deleted": False}


def test_a_missing_module_reports_source_stale(project):
    _save(project)
    (project / "blueprints" / "bp-abc-123456.py").unlink()
    got = blueprint_service.get_document(1, "bp-abc-123456")
    assert got["source"] == "" and got["source_stale"] is True


def test_a_hand_edited_module_reports_source_stale(project):
    _save(project)
    (project / "blueprints" / "bp-abc-123456.py").write_bytes(b"hand = 1\n")
    got = blueprint_service.get_document(1, "bp-abc-123456")
    assert got["source"] == "hand = 1\n" and got["source_stale"] is True


def test_a_missing_project_folder_is_refused(project):
    import shutil

    shutil.rmtree(project)
    with pytest.raises(BridgeError) as error:
        _save(project)
    assert error.value.code == "SAVE_FAILED"


def test_save_refuses_a_document_of_another_scene(project):
    _save(project)
    path = project / "blueprints" / "bp-abc-123456.json"
    document = json.loads(path.read_text(encoding="utf-8"))
    document["scene"] = "another-scene"
    path.write_text(json.dumps(document), encoding="utf-8")

    with pytest.raises(BridgeError) as error:
        _save(project)
    assert error.value.code == "BLUEPRINT_NOT_FOUND"
    assert json.loads(path.read_text(encoding="utf-8"))["scene"] == "another-scene"


def test_delete_refuses_a_document_of_another_scene(project):
    _save(project)
    path = project / "blueprints" / "bp-abc-123456.json"
    document = json.loads(path.read_text(encoding="utf-8"))
    document["scene"] = "another-scene"
    path.write_text(json.dumps(document), encoding="utf-8")

    with pytest.raises(BridgeError) as error:
        blueprint_service.delete_document(1, "bp-abc-123456")
    assert error.value.code == "BLUEPRINT_NOT_FOUND"
    assert path.exists()


def test_a_foreign_scene_is_refused(project):
    with pytest.raises(BridgeError) as error:
        blueprint_service.list_documents(2)
    assert error.value.code == "NO_SCENE_KEY"


def test_operations_without_an_open_project_are_refused(monkeypatch):
    monkeypatch.setattr(project_service, "_project", None)
    with pytest.raises(BridgeError) as error:
        blueprint_service.list_documents(1)
    assert error.value.code == "NO_ACTIVE_PROJECT"


def test_malformed_save_payloads_are_refused(project):
    graph = {"version": 1, "nodes": [], "edges": []}
    payloads = [
        {},
        {"id": "../x", "name": "A", "graph": graph, "python": "x = 1\n"},
        {"id": "bp-abc-123456", "name": "", "graph": graph, "python": "x = 1\n"},
        {"id": "bp-abc-123456", "name": "A", "graph": {"version": 1, "nodes": []}, "python": "x = 1\n"},
        {"id": "bp-abc-123456", "name": "A", "graph": graph, "python": ""},
    ]
    for payload in payloads:
        with pytest.raises(BridgeError) as error:
            blueprint_service.save_document(1, payload)
        assert error.value.code == "INVALID_ARGUMENT", payload


def test_list_survives_a_hand_edited_updated_at(project):
    _save(project)
    path = project / "blueprints" / "bp-abc-123456.json"
    document = json.loads(path.read_text(encoding="utf-8"))
    document["updated_at"] = "yesterday"
    path.write_text(json.dumps(document), encoding="utf-8")

    listed = blueprint_service.list_documents(1)
    assert [item["id"] for item in listed["documents"]] == ["bp-abc-123456"]
    assert listed["documents"][0]["updated_at"] == 0


def test_variables_count_towards_the_payload_limit(project):
    payload = {
        "id": "bp-abc-123456", "name": "A",
        "graph": {"version": 1, "nodes": [], "edges": []},
        "variables": [{"name": "big", "value": "x" * (2 * 1024 * 1024), "type": "text"}],
        "python": "x = 1\n",
    }
    with pytest.raises(BridgeError) as error:
        blueprint_service.save_document(1, payload)
    assert error.value.code == "INVALID_ARGUMENT"


def test_delete_failures_use_a_file_operation_code(project):
    _save(project)
    path = project / "blueprints" / "bp-abc-123456.json"
    path.unlink()
    path.mkdir()
    with pytest.raises(BridgeError) as error:
        blueprint_service.delete_document(1, "bp-abc-123456")
    assert error.value.code == "FILE_OPERATION_FAILED"
