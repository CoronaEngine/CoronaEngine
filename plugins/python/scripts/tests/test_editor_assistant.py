from pathlib import Path
from zipfile import ZipFile

import pytest

from editor import chat as editor_chat
from editor import operations as editor_operations
from editor import package as editor_package
from shared import project_service
from shared.errors import BridgeError
from mcp_server import tools
from shared import signals


@pytest.fixture
def archive(tmp_path, monkeypatch):
    monkeypatch.setattr(project_service, "_project", {"root": tmp_path, "scene": 1})
    return project_service.operation_session()


def test_mcp_disconnect_keeps_manual_leases(archive):
    pytest.importorskip("fastmcp")
    from editor import leases as editor_leases
    from mcp_server.server import disconnect_clients

    request = dict(session=archive.token, domain="scene", action="begin")
    for client, source, prop in (("editor", "user", "visible"), ("agent", "external-agent", "transform")):
        with signals.operation_scope(signals.OperationOrigin(client, source=source)):
            editor_leases.control(dict(request, target=dict(documentId=1, objectId=3, property=prop)))
    try:
        disconnect_clients()
        active = editor_leases.control(dict(session=archive.token, action="list"))
        assert [lease["clientId"] for lease in active] == ["editor"]
    finally:
        editor_leases.cleanup("editor")


def test_pairing_is_project_local_and_does_not_persist_credentials(archive):
    def chat(action, **kwargs):
        return editor_chat.chat(dict(action=action, session=archive.token, **kwargs))

    key = chat("pair", agent="test")["key"]
    other = chat("pair", agent="other")["key"]
    chat("send", agent="test", text="go", context={"actor": {"name": "cube"}})
    chat("send", agent="other", text="private-to-other")
    with pytest.raises(BridgeError):
        tools.assistant_inbox(archive.token, "test", other)
    origin = signals.OperationOrigin(client_id="harness")
    with signals.operation_scope(origin):
        inbox = tools.assistant_inbox(archive.token, "test", key)
        assert len(inbox["tasks"]) == 1 and "private-to-other" not in str(inbox)
        task = inbox["tasks"][0]
        assert task["context"]["actor"]["name"] == "cube"
        assert tools.assistant_reply(archive.token, "test", key, task["id"], "done")["accepted"]
        with pytest.raises(BridgeError):
            tools.assistant_reply(archive.token, "test", key, task["id"], "again")
    journal = editor_operations._read({"session": archive.token})
    assert journal[-1]["source"] == "external-agent" and journal[-1]["agentId"] == "test"
    summary = chat("compact", agent="test")["summary"]["test"]
    assert "done" in summary["text"]
    assert tools.assistant_inbox(archive.token, "test", key)["recent"] == []
    path = archive.root / "logs/assistant.json"
    assert key not in path.read_text(encoding="utf-8")
    assert len(chat("read")["messages"]) == 3
    project_service._project["operation_session"] = "new"
    with pytest.raises(BridgeError):
        chat("send", agent="test", text="stale")
    with pytest.raises(BridgeError):
        tools.assistant_inbox("new", "test", key)
    assert len(editor_chat.chat({"session": "new"})["messages"]) == 3


def test_cancel_and_rotation(archive):
    def chat(action, **params):
        return editor_chat.chat(dict(session=archive.token, agent="demo", action=action, **params))
    key = chat("pair")["key"]
    with pytest.raises(BridgeError):
        chat("send", text="offline", answer="local only")
    task = chat("send", text="test")["messages"][-1]
    chat("cancel", id=task["id"])
    assert not tools.assistant_inbox(archive.token, "demo", key)["tasks"]
    chat("pair")
    with pytest.raises(BridgeError):
        tools.assistant_inbox(archive.token, "demo", key)
    chat("remove")
    assert "demo" not in chat("read")["agents"]


def test_archive_exports_are_scoped(archive):
    root = archive.root
    (root / "assets").mkdir()
    (root / "assets/a.dat").write_bytes(b"cube")
    editor_chat.chat(dict(session=archive.token, action="send", text="hello", answer="world"))
    editor_operations.record(archive, "scene", "agent.property", {"objectId": 4})
    assert editor_operations._read({"session": archive.token})[-1]["source"] == "builtin-ai"
    for kind, logs, files in [
        ("assets", False, {"assets/a.dat"}),
        ("assets", True, {"assets/a.dat", "logs/operations.jsonl"}),
        ("logs", False, {"logs/operations.jsonl"}),
    ]:
        result = editor_package.export(root, kind, logs, lambda *_: None)
        assert Path(result).parent == root / "exports"
        with ZipFile(result) as contents:
            assert set(contents.namelist()) == files
            if "logs/operations.jsonl" in files:
                assert b"hello" not in contents.read("logs/operations.jsonl")


def test_package_errors_and_session_boundary(archive, monkeypatch):
    monkeypatch.setenv("CORONA_PLAYER_RUNTIME", str(archive.root / "absent"))
    params = dict(session=archive.token)
    editor_package.package(dict(**params, action="start", kind="game"))
    editor_package._thread.join(5)
    status = editor_package.package(params)
    assert status["state"] == "failed" and "Player Runtime" in status["error"]
    assert not list((archive.root / "exports").iterdir())
    with pytest.raises(BridgeError):
        editor_package.package({"session": "old"})
    with pytest.raises(BridgeError):
        editor_package.package(dict(**params, action="start", kind="../x"))


def test_reopen_reports_only_unfinished_mixed_transactions(archive):
    for tx in ("finished", "interrupted", "rolled-back"):
        with signals.operation_scope(signals.OperationOrigin("editor", transaction_id=tx)):
            editor_operations.record(archive, "project", "transaction.begin", {})
            if tx != "interrupted":
                action = "transaction.commit" if tx == "finished" else "transaction.rollback"
                editor_operations.record(archive, "project", action, {})
    project_service._project["operation_session"] = "reopened"
    status = tools.edit_status(1, 0)["journal"]
    assert status == {"interrupted": [{"transactionId": "interrupted", "taskId": None}],
                      "persistenceError": False}
