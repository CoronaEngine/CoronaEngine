import json
import threading
import time

import pytest
from websockets.sync.client import connect
from websockets.exceptions import ConnectionClosed, InvalidStatus

from host.ui_rpc import UiRpc


def client(server):
    ws = connect(server.url, origin="null", proxy=None)
    ws.send(server.token)
    return ws


def send(ws, method, value):
    ws.send(json.dumps(dict(jsonrpc="2.0", id=1, method=method, params={"value": value})))


def drain(server, count):
    deadline = time.monotonic() + 3
    while server.pending.qsize() < count:
        assert time.monotonic() < deadline
        time.sleep(0.005)
    server.drain()


def test_connections_are_isolated_and_dispatch_runs_on_runtime_thread():
    owner = threading.get_ident()
    def dispatch(name, params):
        assert threading.get_ident() == owner
        return params["value"]
    with UiRpc(dispatch) as server:
        with client(server) as a, client(server) as b:
            send(a, "project.current", "first")
            send(b, "project.current", "second")
            drain(server, 2)
            assert json.loads(a.recv(2)) == {"jsonrpc": "2.0", "id": 1, "result": "first"}
            assert json.loads(b.recv(2))["result"] == "second"
    assert not server.thread.is_alive()


def test_authentication_origin_and_errors():
    def fail(name, params):
        raise ValueError("invalid project")
    with UiRpc(fail) as server:
        with pytest.raises(InvalidStatus):
            connect(server.url, origin="https://example.org", proxy=None)
        with connect(server.url, origin="null", proxy=None) as ws:
            ws.send("wrong")
            with pytest.raises(ConnectionClosed):
                ws.recv(2)
        with client(server) as ws:
            send(ws, "project.open", 0)
            drain(server, 1)
            error = json.loads(ws.recv(2))["error"]
            assert error["data"]["code"] == "SERVICE_FAILED"
            assert error["message"] == "invalid project"
            send(ws, "game.quit", 0)
            assert json.loads(ws.recv(2))["error"]["code"] == -32601


def test_shutdown_discards_pending_work():
    with UiRpc(lambda *_: pytest.fail("unexpected dispatch")) as server:
        ws = client(server)
        send(ws, "project.save", 1)
        deadline = time.monotonic() + 2
        while server.pending.empty():
            assert time.monotonic() < deadline
            time.sleep(.005)
    assert not server.thread.is_alive()
    with pytest.raises(ConnectionClosed):
        ws.recv(2)


def test_editor_loop_publishes_endpoint_and_releases_it(monkeypatch):
    import os
    from host import bootstrap

    monkeypatch.setattr(bootstrap, "_game_runtime", None)
    monkeypatch.delenv("CORONA_UI_RPC", raising=False)
    def run_loop(engine, session, *, phase, drain):
        port, token = os.environ["CORONA_UI_RPC"].split(":")
        assert int(port) > 0 and len(token) == 64
        assert drain.__self__.thread.is_alive()
        return "stopped"

    monkeypatch.setattr(bootstrap.host_loop, "run_loop", run_loop)
    assert bootstrap.loop() == "stopped"
    assert "CORONA_UI_RPC" not in os.environ


def test_disconnected_page_cannot_leave_queued_writes():
    calls = []
    with UiRpc(lambda method, params: calls.append(method)) as server:
        with client(server) as ws:
            send(ws, "project.save", 1)
            ws.send("invalid json")
            assert json.loads(ws.recv(2))["error"]["code"] == -32700
        # A new connection can reuse the same id and get its own response.
        with client(server) as fresh:
            send(fresh, "project.current", 2)
            drain(server, 2)
            assert json.loads(fresh.recv(2))["result"] is None
            assert calls == ["project.current"]


def test_bounded_queue_rejects_excess_work():
    import queue

    with UiRpc(lambda method, params: params) as server:
        server.pending = queue.Queue(maxsize=1)
        with client(server) as ws:
            send(ws, "project.current", 1)
            ws.send(json.dumps(dict(jsonrpc="2.0", id=2, method="project.save")))
            error = json.loads(ws.recv(2))
            assert error["id"] == 2 and error["error"]["code"] == -32001
            drain(server, 1)
            assert json.loads(ws.recv(2))["result"] == {"value": 1}


def test_game_loop_dispatches_only_game_methods(monkeypatch):
    import os
    from host import bootstrap
    import signals

    calls = []
    from types import SimpleNamespace
    monkeypatch.setattr(bootstrap, "_game_runtime", SimpleNamespace(exiting=False))
    engine = SimpleNamespace(state=lambda: SimpleNamespace(should_exit=False))
    monkeypatch.setattr(bootstrap.native, "require", lambda: SimpleNamespace(engine=engine))
    monkeypatch.setattr(signals, "dispatch", lambda name, params: calls.append(name) or {"state": "playing"})

    def run_loop(engine, session, *, phase, drain):
        server = drain.__self__
        assert os.environ["CORONA_UI_RPC"] == f"{server.port}:{server.token}"
        with client(server) as ws:
            send(ws, "project.save", 1)
            assert json.loads(ws.recv(2))["error"]["code"] == -32601
            send(ws, "game.info", 1)
            assert session is bootstrap._GameSession
            deadline = time.monotonic() + 3
            while server.pending.empty():
                assert time.monotonic() < deadline
                time.sleep(.005)
            drain()
            assert json.loads(ws.recv(2))["result"]["state"] == "playing"
        return "stopped"

    monkeypatch.setattr(bootstrap.host_loop, "run_loop", run_loop)
    assert bootstrap.loop() == "stopped"
    assert calls == ["game.info"]
    assert "CORONA_UI_RPC" not in os.environ


def test_quitting_game_skips_frame_and_duplicate_cleanup(monkeypatch):
    from types import SimpleNamespace
    from host import bootstrap

    # game.quit already released scene references before requesting engine exit.
    game = SimpleNamespace(exiting=True)
    monkeypatch.setattr(bootstrap, "_game_runtime", game)
    bootstrap._GameSession.update_runtime()
    assert bootstrap._GameSession.shutdown_runtime()["runtime_state"] == "stopped"


def test_window_close_does_not_touch_released_scene(monkeypatch):
    from types import SimpleNamespace
    from host import bootstrap

    state = SimpleNamespace(should_exit=False)
    host = SimpleNamespace(engine=SimpleNamespace(state=lambda: state))
    monkeypatch.setattr(bootstrap.native, "require", lambda: host)
    stopped = []
    def frame():
        raise ReferenceError("expired object")
    game = SimpleNamespace(exiting=False, update=frame,
                           stop=lambda **kw: stopped.append(kw))
    monkeypatch.setattr(bootstrap, "_game_runtime", game)
    with pytest.raises(ReferenceError):
        bootstrap._GameSession.update_runtime()
    state.should_exit = True
    bootstrap._GameSession.update_runtime()
    bootstrap._GameSession.shutdown_runtime()
    assert stopped == [{"scene_alive": False}]


def test_reflection_session_per_editor_socket_and_game_denied():
    owner = threading.get_ident()
    closed = []

    class Session:
        def __init__(self):
            self.counter = 0

        def call(self, method, params):
            assert threading.get_ident() == owner
            self.counter += 1
            return self.counter

        def close(self):
            assert threading.get_ident() == owner
            closed.append(self.counter)

    with UiRpc(lambda *_: 100, reflection_factory=Session) as server:
        with client(server) as first, client(server) as second:
            for ws, expected in [(first, 1), (first, 2), (second, 1)]:
                send(ws, "reflection.describe", 0)
                drain(server, 1)
                assert json.loads(ws.recv(2))["result"] == expected
            send(first, "project.current", 0)
            drain(server, 1)
            assert json.loads(first.recv(2))["result"] == 100
    assert sorted(closed) == [1, 2]
    with UiRpc(lambda *_: 100, game=True) as server:
        with client(server) as ws:
            send(ws, "reflection.describe", 0)
            assert json.loads(ws.recv(2))["error"]["code"] == -32601


def test_scene_notifications_coalesce_per_tick_and_only_reach_editor_clients():
    revision = 0
    with UiRpc(lambda *_: 7, scene_revision=lambda: revision) as server:
        with client(server) as a, client(server) as b:
            for ws in (a, b):
                send(ws, "project.current", 1)
            drain(server, 2)
            for ws in (a, b):
                assert json.loads(ws.recv(2))["result"] == 7
            revision += 3
            server.drain()
            server.drain()
            for ws in (a, b):
                assert json.loads(ws.recv(2)) == {"jsonrpc":"2.0", "method":"scene.changed", "params":{}}
                with pytest.raises(TimeoutError):
                    ws.recv(.05)
    with UiRpc(lambda *_: 7, game=True, scene_revision=lambda: pytest.fail("game read scene")) as server:
        with client(server) as ws:
            send(ws, "game.current", 1)
            drain(server, 1)
            assert json.loads(ws.recv(2))["result"] == 7
