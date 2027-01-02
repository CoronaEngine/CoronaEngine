import json
import threading
import time
from http.server import BaseHTTPRequestHandler, HTTPServer

import pytest

from editor import agent, chat, operations
from shared import project_service
from shared.errors import BridgeError


@pytest.fixture
def call(tmp_path, monkeypatch):
    monkeypatch.setenv("LOCALAPPDATA", str(tmp_path))
    monkeypatch.setattr(project_service, "_project", {"root": tmp_path, "scene": 1})
    session = project_service.operation_session().token

    def request(action="read", **params):
        return chat.chat(dict(session=session, agent=agent.NAME, action=action, **params))

    return request


def send(call):
    return call("send", text="移动到 (4, 5, 3)", model="test",
                context=dict(sceneId=1, projectEpoch=9, teaching="private lesson",
                             actor=dict(id=12, guid="cube", position=[1, 2, 3])))


def finish(call):
    deadline = time.monotonic() + 4
    while time.monotonic() < deadline:
        state = call()
        if not state["running"]:
            return state
        time.sleep(.01)
    pytest.fail("model worker did not finish")


def test_model_round_trip(call, monkeypatch, tmp_path):
    requests = []
    answers = [{"inspect": "selection"}, {"answer": "请预览", "changes": [
        {"field": "x", "value": 4, "actor": 999}, {"field": "y", "value": 5}]}]

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            requests.append((self.headers.get("Authorization"), json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
            self.send_response(200)
            self.end_headers()
            self.wfile.write(json.dumps({"choices": [{"message": {"content": json.dumps(answers.pop(0))}}]}).encode())

    with HTTPServer(("127.0.0.1", 0), Handler) as server:
        monkeypatch.setenv("CORONA_MODEL_ENDPOINT", f"http://127.0.0.1:{server.server_port}/v1/chat/completions")
        monkeypatch.setenv("CORONA_MODEL_API_KEY", "private-key")
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            assert agent.NAME in call()["agents"]
            with pytest.raises(BridgeError):
                call("pair")
            assert send(call)["running"]
            state = finish(call)
        finally:
            server.shutdown()
            thread.join()
    assert requests[0][0] == "Bearer private-key"
    assert requests[0][1]["model"] == "test"
    assert "cube" not in str(requests[0]) and "cube" in str(requests[1])
    assert "private lesson" not in str(requests)
    assert state["messages"][-2]["status"] == "done"
    assert state["messages"][-1]["text"] == "请预览"
    task = state["suggestion"]["task"]
    assert task["projectEpoch"] == 9
    assert task["commands"][0] == dict(kind="actor.set", actor=12, guid="cube",
                                       property="transform.position.0", expected=1, value=4)
    assert task["commands"][1]["expected"] == 2
    assert not call("dismiss", id=state["suggestion"]["message"])["suggestion"]
    saved = (tmp_path / "logs/assistant.json").read_text(encoding="utf-8")
    for secret in ("private-key", "private lesson", "cube"):
        assert secret not in saved and secret not in str(call())


@pytest.mark.parametrize("switch", [True, False])
def test_late_response_is_discarded(call, monkeypatch, switch):
    started, release = threading.Event(), threading.Event()
    workers = []

    def delayed(*args):
        workers.append(threading.current_thread())
        started.set()
        release.wait(3)
        return "late reply"

    monkeypatch.setattr(agent, "complete", delayed)
    task = send(call)["running"]["id"]
    assert started.wait(2)
    try:
        with pytest.raises(BridgeError):
            send(call)
        if switch:
            project_service._project["operation_session"] = "new"
        else:
            call("cancel", id=task)
    finally:
        release.set()
        workers[0].join(3)
    state = chat.chat({"session": "new"}) if switch else call()
    assert state["messages"][0]["status"] == "cancelled"
    assert len(state["messages"]) == 1 and not state["running"]


def test_failure_is_sanitized_and_recoverable(call, monkeypatch):
    def fail(*args):
        raise ValueError("private-key")

    monkeypatch.setattr(agent, "complete", fail)
    send(call)
    result = finish(call)
    assert result["messages"][0]["status"] == "failed" and "private-key" not in str(result)
    monkeypatch.setattr(agent, "complete", lambda *_: "ok")
    send(call)
    assert finish(call)["messages"][-1]["text"] == "ok"


def test_document_and_tool_limits(monkeypatch):
    assert agent.commands({"blueprint": {"documentId": "a", "name": "old"}},
                          [{"field": "name", "value": "new"}])[0]["expected"] == "old"
    ui = {"ui": {"screenId": "a", "widgetId": "b", "text": "Start"}}
    assert agent.commands(ui, [{"field": "text", "value": "开始"}])[0]["widgetId"] == "b"
    with pytest.raises(agent.AgentError):
        agent.commands(ui, [{"field": "run", "value": "script"}])
    monkeypatch.setattr(agent, "complete", lambda *_: '{"inspect":"lesson"}')
    with pytest.raises(agent.AgentError, match="重复"):
        agent.run("test", "question", {}, {}, threading.Event(), lambda _: None)


def test_single_edit_journal_names_the_model(call):
    call()
    token = project_service.operation_session().token
    task = "assistant-model-123"
    operations._append(dict(session=token, edits=[
        dict(domain="scene", action="agent.property", target=dict(documentId=1, objectId=12)),
        dict(domain="project", action="agent.applied", target=dict(documentId=1, objectId=task)),
    ]))
    entry = operations._read({"session": token})[-2]
    assert entry["agentId"] == agent.NAME and entry["taskId"] == task


def test_project_switch_stops_followup_requests(call, monkeypatch):
    calls = []

    def inspect(*args):
        calls.append(args)
        project_service._project["operation_session"] = "new"
        return '{"inspect":"selection"}'

    monkeypatch.setattr(agent, "complete", inspect)
    send(call)
    deadline = time.monotonic() + 3
    while chat._job and time.monotonic() < deadline:
        time.sleep(.01)
    assert not chat._job and len(calls) == 1
    assert chat.chat({"session": "new"})["messages"][0]["status"] == "cancelled"
