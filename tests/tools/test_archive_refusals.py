"""Services raise their refusals; nothing maps message text or payload shapes to a code.

`documents` used to answer ``{"success": False, "error": CODE}`` and `project_files`
matched exception messages against a prefix table. Both are gone: each site raises
``BridgeError(code, message)`` where it detects the problem, so the dispatcher and the
bridge only ever see one failure shape. Success values stay data and are never sniffed.
"""
import hashlib
import json
from pathlib import Path
import sys

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

from runtime.archive import documents, project_files, script_files  # noqa: E402
from runtime.bridge_errors import BridgeError  # noqa: E402
from runtime.registry import LazyPythonScriptService  # noqa: E402
from plugins.ProjectArchive.main import ProjectArchive  # noqa: E402


@pytest.fixture
def project(tmp_path, monkeypatch):
    """Point each service's session guard at a temporary project root."""
    monkeypatch.setattr(documents, "require_project_session", lambda request: (tmp_path, None))
    monkeypatch.setattr(project_files, "require_project_session", lambda request: (tmp_path, None))
    monkeypatch.setattr(script_files, "require_project_session", lambda request: (tmp_path, None))
    return tmp_path


def test_a_document_route_outside_the_project_is_refused(project):
    with pytest.raises(BridgeError) as raised:
        documents.read_document({"document": "../outside.json"})

    assert raised.value.code == "INVALID_PROJECT_DOCUMENT"


def test_reserved_document_routes_are_refused(project):
    for route in ("assets.manifest.json", "Scripts/files/doc.json"):
        with pytest.raises(BridgeError) as raised:
            documents.read_document({"document": route})
        assert raised.value.code == "INVALID_PROJECT_DOCUMENT", route


def test_a_lost_document_compare_and_swap_is_refused(project):
    with pytest.raises(BridgeError) as raised:
        documents.commit_document({"document": "ui/doc.json", "content": {}, "version": "stale"})

    assert raised.value.code == "DOCUMENT_CONFLICT"


def test_a_document_read_keeps_its_success_shape(project):
    result = documents.read_document({"document": "ui/doc.json", "revision_only": True})

    assert result["success"] is True
    assert result["revision"] == hashlib.sha256(b"").hexdigest()
    assert result["content"] is None
    assert result["corrupt"] is False


def test_the_archive_root_cannot_be_deleted(project):
    with pytest.raises(BridgeError) as raised:
        project_files.file_manager({"op": "delete_item", "path": ""})

    assert raised.value.code == "PERMISSION_DENIED"


def test_project_tree_does_not_follow_directory_links(project):
    directory = project / "Actors"
    directory.mkdir()
    link = project / "linked"
    if sys.platform == "win32":
        import _winapi
        _winapi.CreateJunction(str(directory), str(link))
    else:
        link.symlink_to(directory, target_is_directory=True)

    tree = project_files.file_manager({"op": "get_file_tree", "path": ""})
    entries = {child["name"]: child for child in tree["children"]}
    assert entries["Actors"]["isDirectory"]
    assert not entries["linked"]["isDirectory"]
    assert "children" not in entries["linked"]


def test_an_unknown_file_operation_is_refused(project):
    with pytest.raises(BridgeError) as raised:
        project_files.file_manager({"op": "nope", "path": ""})

    assert raised.value.code == "INVALID_ARGUMENT"


def test_an_unsafe_file_name_is_refused(project):
    (project / "Actors").mkdir()

    with pytest.raises(BridgeError) as raised:
        project_files.file_manager({"op": "create_folder", "path": "Actors", "name": ".."})

    assert raised.value.code == "INVALID_ARGUMENT"


def test_a_rename_onto_an_existing_item_is_refused(project):
    (project / "a.txt").write_text("a", encoding="utf-8")
    (project / "b.txt").write_text("b", encoding="utf-8")

    with pytest.raises(BridgeError) as raised:
        project_files.file_manager({"op": "rename_item", "path": "a.txt", "name": "b.txt"})

    assert raised.value.code == "CONFLICT"


def test_a_missing_script_document_is_data_not_a_refusal(project):
    assert script_files.ProjectFiles.load({"key": "workspace"}) == {"status": "missing"}


def test_a_saved_document_owns_no_script(project):
    scope = {"key": "workspace", "archive_session": "session", "project_path": str(project)}
    document = {"target": {"id": "target"}, "workspace": {"nodes": [{"id": "node"}]}}

    saved = script_files.ProjectFiles.save({**scope, "document": document})

    assert saved["status"] == "saved"
    assert set(saved) == {"status", "document", "revision", "document_path"}
    index = project / saved["document_path"]
    folder = index.parent
    record = json.loads(index.read_text(encoding="utf-8"))
    assert set(record) == {"document", "revision", "document_path"}
    assert record["document"] == document
    assert record["revision"] == saved["revision"]
    assert len(record["revision"]) == 64

    # An old record may still point at a script, and an interrupted save may have left
    # one behind; the next save rewrites the record and sweeps the folder clean.
    (folder / f"{'a' * 64}.py").write_text("# stale revision\n", encoding="utf-8")
    legacy = {"document": {"workspace": {}}, "revision": "legacy",
              "code_path": "Scripts/files/legacy.py",
              "document_path": saved["document_path"]}
    index.write_text(json.dumps(legacy), encoding="utf-8")
    assert script_files.ProjectFiles.load(scope) == {"status": "loaded", **legacy}

    resaved = script_files.ProjectFiles.save({**scope, "document": document})

    assert "code_path" not in resaved
    assert list(folder.glob("*.py")) == []


def test_the_retired_script_field_is_not_a_save_key(project):
    with pytest.raises(BridgeError) as raised:
        script_files.ProjectFiles.save({"key": "workspace", "code": "# retired\n", "document": {}})

    assert raised.value.code == "INVALID_ARGUMENT"


def test_asset_operation_validates_its_request(project):
    # `require_keys` runs before any manifest work; a missing import here is a NameError
    # that the packaged smoke caught only when an actor with a model was created.
    from runtime.archive.assets import asset_operation

    assert asset_operation({
        "root": str(project), "op": "contains", "route": "Assets/Models/x.ply",
        "allow_missing": True,
    }) == {"found": False}


def test_an_initializing_service_refuses_with_a_retryable_code(monkeypatch):
    service = LazyPythonScriptService("demo", "no_such_module", "Thing")
    monkeypatch.setattr(service, "start_background_load", lambda: None)

    with pytest.raises(BridgeError) as raised:
        service.load({})

    assert raised.value.code == "SERVICE_UNAVAILABLE"


def test_a_degraded_service_refuses_with_the_initialization_error(monkeypatch):
    service = LazyPythonScriptService("demo", "no_such_module", "Thing")
    monkeypatch.setattr(service, "start_background_load", lambda: None)
    monkeypatch.setattr(service, "_state", "degraded")
    monkeypatch.setattr(service, "_initialization_error", RuntimeError("boom"))

    with pytest.raises(BridgeError) as raised:
        service.load({})

    assert raised.value.code == "SERVICE_UNAVAILABLE"
    assert "boom" in raised.value.message


def test_a_failed_scene_write_is_a_refusal_not_a_value(project):
    with pytest.raises(BridgeError) as raised:
        ProjectArchive.save({
            "project_path": str(project / "missing"),
            "actors_only": True,
            "scene": {"id": "scene.ini", "actors": []},
        })

    assert raised.value.code == "SAVE_FAILED"


def test_a_malformed_save_request_is_refused_as_invalid_argument(project):
    with pytest.raises(BridgeError) as raised:
        ProjectArchive.save({})

    assert raised.value.code == "INVALID_ARGUMENT"


def test_an_unsupported_load_policy_is_a_caller_error(project):
    with pytest.raises(BridgeError) as raised:
        ProjectArchive.parse({"path": str(project), "load_policy": "bogus"})

    assert raised.value.code == "INVALID_ARGUMENT"


def test_a_malformed_archive_is_still_a_data_outcome(project):
    # An unreadable scene is an outcome with diagnostics (the Web asks the user what to
    # do), not a refusal; only caller mistakes raise.
    broken = project / "broken"
    broken.mkdir()
    (broken / "scene.ini").write_text("this is not an ini\n", encoding="utf-8")

    result = ProjectArchive.parse({"path": str(broken)})

    assert result["ok"] is False
    assert result["status"] == "invalid_archive"
    assert result["diagnostics"]


def test_project_info_on_a_missing_project_is_refused(project):
    with pytest.raises(BridgeError) as raised:
        ProjectArchive.project_info({"path": str(project / "missing")})

    assert raised.value.code == "INVALID_PROJECT_PATH"


def test_an_unwritable_ini_is_a_file_operation_failure(project):
    not_a_file = project / "ini_is_a_dir"
    not_a_file.mkdir()

    with pytest.raises(BridgeError) as raised:
        ProjectArchive.editor_settings({
            "ini": str(not_a_file), "section": "General", "updates": {"last_project": "P:/w"},
        })

    assert raised.value.code == "FILE_OPERATION_FAILED"


def test_the_ui_save_consumes_settings_before_reading_the_project_info(tmp_path):
    # The ProjectSettings panel posts `{path, settings}`; the service consumes `settings`
    # and then reads the stored metadata back through `project_info`, whose strict key check
    # only accepts `path`. Forwarding the original request refused every UI save.
    from runtime.archive.project import create_project, update_metadata

    created = create_project({"path": str(tmp_path / "world"), "name": "Before"})
    saved = update_metadata({"path": created["path"],
                             "settings": {"archive_session": "session", "name": "After",
                                          "core_version": "2.0.0"}})

    assert saved["name"] == "After"
    assert saved["core_version"] == "2.0.0"
