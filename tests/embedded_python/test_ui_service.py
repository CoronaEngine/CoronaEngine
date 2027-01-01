"""The UI service turns editor signals into project files.

The project service is faked at the state level, like the blueprint service
tests: ui_service only reads the root from the open project.
"""
import hashlib
import json
from pathlib import Path

import pytest

from shared import project_service  # noqa: E402
from shared import signals  # noqa: E402
from ui import service as ui_service  # noqa: E402
from shared.errors import BridgeError  # noqa: E402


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


def test_mcp_ui_revision_protects_draft_and_logs_origin(project):
    from mcp_server import tools
    ui_service.save_document({"document": _document()})
    local = ui_service.load_document()
    other = tools.ui_load()
    other["document"]["screens"][0]["widgets"][1]["rect"]["x"] = 101
    saved = tools.ui_save(other["document"], other["session"], other["revision"])
    assert saved["saved"]
    local["document"]["screens"][0]["widgets"][1]["rect"]["x"] = 202
    refused = ui_service.save_document({**local, "overwrite_page": True})
    assert refused["reason"] == "document_modified"
    assert refused["document"] == other["document"] == ui_service.load_document()["document"]
    rows = [json.loads(line) for line in
            (project / "logs" / "operations.jsonl").read_text(encoding="utf-8").splitlines()]
    assert rows[1]["source"] == "external-agent"
    assert rows[1]["changes"] == [{"path": ["screens", "s-hud", "widgets", "w-btn", "rect", "x"],
                                   "before": 860, "after": 101}]
    assert rows[2]["status"] == "conflict"


def test_session_rejects_late_edits_and_does_not_share_cache(project, monkeypatch):
    token = signals.dispatch("editor.session", {"scene": 1})
    edit = {"session": token, "scene": 1, "domain": "scene", "action": "property.update",
            "target": {"objectId": 2}, "source": "external-agent"}
    signals.dispatch("editor.record", edit)
    assert signals.dispatch("editor.recent", edit)[0]["source"] == "user"
    other = project.parent / "other"
    other.mkdir()
    monkeypatch.setattr(project_service, "_project", {"root": other, "scene": 1})
    with pytest.raises(BridgeError, match="session"):
        signals.dispatch("editor.record", edit)
    assert not (other / "logs").exists()
    token2 = signals.dispatch("editor.session", {"scene": 1})
    assert token2 != token
    assert signals.dispatch("editor.recent", {"session": token2}) == []
    monkeypatch.setattr(project_service, "_project", {"root": project, "scene": 1})
    reopened = signals.dispatch("editor.session", {"scene": 1})
    assert reopened != token
    assert signals.dispatch("editor.recent", {"session": reopened})[0]["action"] == "property.update"


def test_two_users_agents_race_on_one_scene_without_mixing_owners(project):
    from concurrent.futures import ThreadPoolExecutor
    from threading import Barrier
    from mcp_server import tools

    ui_service.save_document({"document": _document()})
    wait = Barrier(2)

    def edit(owner):
        with signals.operation_scope(signals.OperationOrigin(
                client_id="client-" + owner, user_id=owner, agent_id="agent-" + owner,
                task_id="task-" + owner, transaction_id="transaction-" + owner)):
            snapshot = tools.ui_load()
            snapshot["document"]["screens"][0]["name"] = owner
            wait.wait(timeout=10)
            return tools.ui_save(snapshot["document"], snapshot["session"], snapshot["revision"])

    with ThreadPoolExecutor(max_workers=2) as pool:
        results = list(pool.map(edit, ["alice", "bob"]))
    assert sorted(result["saved"] for result in results) == [False, True]
    rows = signals.dispatch("editor.recent", {"session": ui_service.load_document()["session"]})[-2:]
    assert [row["status"] for row in rows] == ["success", "conflict"]
    assert {row["userId"] for row in rows} == {"alice", "bob"}
    by_agent = signals.dispatch("editor.recent", {
        "session": ui_service.load_document()["session"], "userId": "bob", "agentId": "agent-bob"})
    assert len(by_agent) == 1 and by_agent[0]["userId"] == "bob"
    assert rows[0]["userId"] == ui_service.load_document()["document"]["screens"][0]["name"]
    for row in rows:
        assert row["sceneId"] == "scene-1"
        assert row["source"] == "external-agent"
        for field in ("client", "agent", "task", "transaction"):
            assert row[field + "Id"] == field + "-" + row["userId"]
    assert signals.current_origin() is None


def test_payload_cannot_claim_another_user_or_agent(project):
    token = signals.dispatch("editor.session", {"scene": 1})
    with signals.operation_scope(signals.OperationOrigin(client_id="desktop", user_id="alice")):
        signals.dispatch("editor.record", {"session": token, "domain": "scene", "action": "edit",
                         "target": {}, "userId": "bob", "agentId": "fake", "clientId": "fake"})
    row = signals.dispatch("editor.recent", {"session": token})[-1]
    assert (row["clientId"], row["userId"], row["agentId"]) == ("desktop", "alice", None)


def _document_batch():
    from blueprint import service as blueprint_service
    ui = ui_service.load_document()
    blueprint_id = "bp-abc-123456"
    graph = {"version": 1, "nodes": [
        {"id": "n1", "type": "on_start", "position": {"x": 0, "y": 0}, "fields": {}}],
        "edges": []}
    saved = blueprint_service.save_document(1, {"id": blueprint_id, "name": "原始",
                                               "graph": graph, "variables": []})
    return {"session": ui["session"], "edits": [
        {"method": "ui.save", "document": _document(), "revision": ui["revision"]},
        {"method": "blueprint.save", "name": "更新", "id": blueprint_id,
         "revision": saved["revision"], "graph": graph, "variables": []},
    ]}


def test_owned_group_undo_redo_checks_all_files_and_does_not_cross_users(project):
    from mcp_server import tools
    batch = _document_batch()
    original = (project / "blueprints/bp-abc-123456.json").read_bytes()
    with signals.operation_scope(signals.OperationOrigin("mcp-a", user_id="alice", agent_id="worker")):
        committed = tools.document_commit(**batch)
    tx = committed["transactionId"]
    rows = signals.dispatch("editor.recent", {"session": batch["session"], "transactionId": tx})
    assert [row["domain"] for row in rows] == ["ui", "blueprint"]
    assert all(row["source"] == "external-agent" for row in rows)
    history = {"session": batch["session"], "transactionId": tx}
    with signals.operation_scope(signals.OperationOrigin("ui-b", user_id="bob")):
        with pytest.raises(BridgeError):
            signals.dispatch("editor.undo", history)
    paths = [project / name for name in ("ui/index.html", "ui/ui.json",
             "blueprints/bp-abc-123456.py", "blueprints/bp-abc-123456.json")]
    saved = [path.read_bytes() for path in paths]
    with signals.operation_scope(signals.OperationOrigin("ui-a", user_id="alice")):
        paths[-1].write_bytes(b"external edit")
        with pytest.raises(BridgeError, match="已被修改"):
            signals.dispatch("editor.undo", history)
        assert [p.read_bytes() for p in paths] == saved[:-1] + [b"external edit"]
        paths[-1].write_bytes(saved[-1])
        signals.dispatch("editor.undo", history)
        assert not paths[0].exists() and not paths[1].exists()
        assert paths[-1].read_bytes() == original
        signals.dispatch("editor.redo", history)
        assert [p.read_bytes() for p in paths] == saved


def test_failed_batch_rolls_back_and_does_not_log_phantom_saves(project):
    batch = _document_batch()
    batch["edits"][1]["revision"] = "stale"
    with pytest.raises(BridgeError) as error:
        signals.dispatch("editor.commit", batch)
    assert error.value.code == "CONFLICT"
    assert not (project / "ui/index.html").exists()
    assert not (project / "ui/ui.json").exists()
    rows = signals.dispatch("editor.recent", batch)
    assert not any(r["domain"] == "ui" and r["status"] == "success" for r in rows)
    assert rows[-1]["action"] == "transaction.rollback"


def _mixed_batch(monkeypatch):
    from types import SimpleNamespace as NS
    from host import native
    actor = NS(guid="cube", name="before")
    world = NS(actor_by_id=lambda i: actor if i == 5 else None)
    monkeypatch.setattr(native, "require", lambda: NS(scene=NS(get=lambda _: world)))
    return actor, dict(_document_batch(), scene=1, task_id="example", commands=[
        dict(kind="actor.set", actor=5, guid="cube", property="name", expected="before", value="after")])


def test_mixed_task_ownership_and_retryable_history(project, monkeypatch):
    from mcp_server import tools
    actor, batch = _mixed_batch(monkeypatch)
    session = batch["session"]
    ui = project / "ui/ui.json"
    bp = project / "blueprints/bp-abc-123456.json"
    old = bp.read_bytes()
    with signals.operation_scope(signals.OperationOrigin("first", user_id="local", agent_id="A")):
        result = tools.document_commit(**batch)
    tx = result["transactionId"]
    assert actor.name == "after" and result["sceneCount"] == 1
    saved = ui.read_bytes(), bp.read_bytes()
    rows = signals.dispatch("editor.recent", {"session": session, "transactionId": tx})
    assert {"scene", "ui", "blueprint"} <= {row["domain"] for row in rows}
    assert all(row["agentId"] == "A" and row["taskId"] == "example" for row in rows)
    with signals.operation_scope(signals.OperationOrigin("second", user_id="local", agent_id="B")):
        with pytest.raises(BridgeError):
            tools.document_undo(session, tx)
    with signals.operation_scope(signals.OperationOrigin("new", user_id="local", agent_id="A")):
        actor.name = "third party"
        with pytest.raises(BridgeError, match="已变化"):
            tools.document_undo(session, tx)
        assert actor.name == "third party" and (ui.read_bytes(), bp.read_bytes()) == saved
        actor.name = "after"
        tools.document_undo(session, tx)
        assert not ui.exists() and bp.read_bytes() == old and actor.name == "before"
        tools.document_undo(session, tx, redo=True)
        assert (ui.read_bytes(), bp.read_bytes()) == saved and actor.name == "after"


def test_mixed_task_conflict_and_stateless_ticket(project, monkeypatch):
    from mcp_server import tools
    actor, batch = _mixed_batch(monkeypatch)
    session = batch["session"]
    original = (project / "blueprints/bp-abc-123456.json").read_bytes()
    with signals.operation_scope(signals.OperationOrigin("first", stateless=True)):
        actor.name = "changed"
        with pytest.raises(BridgeError, match="已变化"):
            tools.document_commit(**batch)
        assert not (project / "ui/ui.json").exists()
        assert (project / "blueprints/bp-abc-123456.json").read_bytes() == original
        actor.name = "before"
        result = tools.document_commit(**batch)
    tx, key = result["transactionId"], result["historyKey"]
    with signals.operation_scope(signals.OperationOrigin("second", stateless=True)):
        for invalid in (None, "other"):
            with pytest.raises(BridgeError):
                tools.document_undo(session, tx, history_key=invalid)
        tools.document_undo(session, tx, history_key=key)
        assert actor.name == "before"
    assert key not in (project / "logs/operations.jsonl").read_text("utf8")


def test_failed_transaction_preserves_intervening_file_write(project):
    from editor import transactions as editor_transactions
    path = project / "external.txt"
    path.write_bytes(b"before")
    with pytest.raises(BridgeError) as failure:
        with editor_transactions.transaction():
            editor_transactions.write({path: b"ours"})
            path.write_bytes(b"someone else")
            raise OSError("later write failed")
    assert failure.value.details["unrestoredFiles"] == ["external.txt"]
    assert path.read_bytes() == b"someone else"


def test_mixed_task_late_scene_failure_restores_documents(project, monkeypatch):
    from editor import scene as editor_scene
    from mcp_server import tools
    actor, batch = _mixed_batch(monkeypatch)
    bp = project / "blueprints/bp-abc-123456.json"
    before = bp.read_bytes()

    def late_failure(*args):
        assert bp.read_bytes() != before and (project / "ui/ui.json").exists()
        raise BridgeError("SERVICE_FAILED", "queued write rejected")

    monkeypatch.setattr(editor_scene, "_apply", late_failure)
    with signals.operation_scope(signals.OperationOrigin("agent")):
        with pytest.raises(BridgeError, match="queued write rejected"):
            tools.document_commit(**batch)
    assert bp.read_bytes() == before and not (project / "ui/ui.json").exists()
    assert actor.name == "before"
    rows = signals.dispatch("editor.recent", {"session": batch["session"], "taskId": "example"})
    assert [r["action"] for r in rows] == ["transaction.begin", "transaction.rollback"]


def test_new_edit_invalidates_redo_and_reopen_invalidates_undo(project, monkeypatch):
    ui_service.save_document({"document": _document()})
    payload = {"session": ui_service.load_document()["session"]}
    signals.dispatch("editor.undo", payload)
    ui_service.save_document({"document": _document()})
    with pytest.raises(BridgeError, match="重做"):
        signals.dispatch("editor.redo", payload)
    monkeypatch.setattr(project_service, "_project", {"root": project, "scene": 1})
    with pytest.raises(BridgeError, match="切换"):
        signals.dispatch("editor.undo", payload)
    with pytest.raises(BridgeError, match="撤销"):
        signals.dispatch("editor.undo", {"session": ui_service.load_document()["session"]})


def test_lease_protects_group_write_history_and_rejects_expired_tokens(project):
    from mcp_server import tools
    batch = _document_batch()
    owner = signals.OperationOrigin("first")
    other = signals.OperationOrigin("second")
    session = batch["session"]
    with signals.operation_scope(owner):
        key = tools.edit_begin(session, "blueprint", {"documentId": "bp-abc-123456"})["leaseId"]
    with signals.operation_scope(other):
        with pytest.raises(BridgeError) as error:
            tools.document_commit(session, batch["edits"])
        assert error.value.code == "CONFLICT"
        assert not (project / "ui/ui.json").exists()
    with signals.operation_scope(owner):
        ui = tools.edit_begin(session, "ui", {"documentId": "ui"})["leaseId"]
        tx = tools.document_commit(session, batch["edits"], lease_ids=[ui, key])
        tools.edit_finish(session, key)
        tools.edit_finish(session, ui)
        with pytest.raises(BridgeError):
            tools.document_undo(session, tx["transactionId"], lease_ids=[ui, key])
    with signals.operation_scope(other):
        blocker = tools.edit_begin(session, "ui", {"documentId": "ui"})["leaseId"]
    with signals.operation_scope(owner):
        with pytest.raises(BridgeError):
            tools.document_undo(session, tx["transactionId"])
    with signals.operation_scope(other):
        tools.edit_finish(session, blocker, cancel=True)
    with signals.operation_scope(owner):
        tools.document_undo(session, tx["transactionId"])


def test_widget_updates_reject_invalid_or_stale_edits_without_writing(project):
    from mcp_server import tools

    ui_service.save_document({"document": _document()})
    current = tools.ui_load()
    args = dict(session=current["session"], revision=current["revision"], widget_id="w-text")
    for patch in ({"id": "new"}, {"type": "button"}, {"action": "quit"},
                  {"style": {"fontSize": 3}}, {"rect": {"h": 0}}):
        with pytest.raises(BridgeError) as error:
            tools.ui_update_widget(**args, changes=patch)
        assert error.value.code == "INVALID_ARGUMENT"
    for key in ("session", "revision"):
        with pytest.raises(BridgeError) as error:
            tools.ui_delete_widget(**{**args, key: "stale"})
        assert error.value.code == "CONFLICT"
    assert tools.ui_load() == current
    page = project / "ui/index.html"
    page.write_text("external", encoding="utf8")
    refused = tools.ui_delete_widget(**args)
    assert not refused["saved"] and refused["reason"] == "page_modified"
    assert page.read_text(encoding="utf8") == "external"
    assert tools.ui_load()["document"] == current["document"]


def test_widget_tools_target_screens_and_respect_other_owners(project):
    from mcp_server import tools

    doc = _document()
    doc["screens"].append(dict(id="s-menu", name="Menu", visibleWhen="menu", widgets=[]))
    ui_service.save_document({"document": doc})
    state = tools.ui_load()
    session = state["session"]
    args = dict(session=session, revision=state["revision"], widget_type="button")
    with pytest.raises(BridgeError):
        tools.ui_create_widget(**args)
    with pytest.raises(BridgeError):
        tools.ui_create_widget(**args, screen_id="missing")
    alice = signals.OperationOrigin("alice")
    with signals.operation_scope(alice):
        key = tools.edit_begin(session, "ui", {"documentId": "ui"})["leaseId"]
    try:
        with signals.operation_scope(signals.OperationOrigin("bob")), pytest.raises(BridgeError) as error:
            tools.ui_create_widget(**args, screen_id="s-menu")
        assert error.value.code == "CONFLICT"
        with signals.operation_scope(alice):
            saved = tools.ui_create_widget(**args, screen_id="s-menu", properties={"action": "restart"},
                                           lease_ids=[key])
        screens = tools.ui_load()["document"]["screens"]
        assert screens[0] == doc["screens"][0]
        assert screens[1]["widgets"] == [saved["widget"]]
    finally:
        with signals.operation_scope(alice):
            tools.edit_finish(session, key)
