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
    from types import SimpleNamespace
    published = []
    monkeypatch.setenv("CORONA_UI_RPC", "inherited")
    monkeypatch.setattr(bootstrap.native, "require", lambda: SimpleNamespace(
        _context=SimpleNamespace(publish_ui_rpc_endpoint=published.append)))

    def run_loop(engine, session, *, phase, drain):
        port, token = published[-1].split(":")
        assert int(port) > 0 and len(token) == 64
        assert drain.__self__.thread.is_alive()
        return "stopped"

    monkeypatch.setattr(bootstrap.host_loop, "run_loop", run_loop)
    assert bootstrap.loop() == "stopped"
    assert published[-1] == ""
    assert os.environ["CORONA_UI_RPC"] == "inherited"


def test_editor_loop_revokes_endpoint_on_failure(monkeypatch):
    from types import SimpleNamespace
    from host import bootstrap

    published = []
    monkeypatch.setattr(bootstrap, "_game_runtime", None)
    monkeypatch.setattr(bootstrap.native, "require", lambda: SimpleNamespace(
        _context=SimpleNamespace(publish_ui_rpc_endpoint=published.append)))

    def fail(*args, **kwargs):
        raise RuntimeError("loop stopped")

    monkeypatch.setattr(bootstrap.host_loop, "run_loop", fail)
    with pytest.raises(RuntimeError, match="loop stopped"):
        bootstrap.loop()
    assert len(published) == 2 and published[0] and published[-1] == ""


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
    from host import bootstrap
    from shared import signals

    calls = []
    from types import SimpleNamespace
    monkeypatch.setattr(bootstrap, "_game_runtime", SimpleNamespace(exiting=False))
    engine = SimpleNamespace(state=lambda: SimpleNamespace(should_exit=False))
    published = []
    monkeypatch.setattr(bootstrap.native, "require", lambda: SimpleNamespace(
        engine=engine, _context=SimpleNamespace(publish_ui_rpc_endpoint=published.append)))
    monkeypatch.setattr(signals, "dispatch", lambda name, params: calls.append(name) or {"state": "playing"})

    def run_loop(engine, session, *, phase, drain):
        server = drain.__self__
        assert published[-1] == f"{server.port}:{server.token}"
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
    assert published[-1] == ""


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


@pytest.mark.parametrize("game", [False, True])
def test_native_engine_calls_never_enter_the_business_queue(game):
    with UiRpc(lambda *_: pytest.fail("unexpected dispatch"), game=game) as server:
        with client(server) as ws:
            for method in ("reflection.describe", "reflection.invoke", "scene.get", "actor.move", "engine.scenes"):
                send(ws, method, 0)
                assert json.loads(ws.recv(2))["error"]["code"] == -32601
            assert server.pending.empty()


def test_connection_identity_survives_queue_without_leaking_between_clients():
    from shared import signals

    def inspect_origin(method, params):
        origin = signals.current_origin()
        return [origin.client_id, origin.transaction_id]

    with UiRpc(inspect_origin) as server:
        with client(server) as a, client(server) as b:
            send(a, "project.current", 1)
            send(b, "project.current", 2)
            drain(server, 2)
            first = json.loads(a.recv(2))["result"]
            other = json.loads(b.recv(2))["result"]
            send(a, "project.current", 3)
            drain(server, 1)
            again = json.loads(a.recv(2))["result"]
            assert first[0] == again[0] != other[0]
            assert first[1] != again[1]
    assert signals.current_origin() is None


def test_cancel_skips_only_the_queued_request_on_this_socket():
    calls = []
    with UiRpc(lambda method, params: calls.append(params["value"])) as server:
        with client(server) as a, client(server) as b:
            send(a, "project.save", "discard")
            send(b, "project.save", "keep")
            a.send(json.dumps({"jsonrpc": "2.0", "method": "$/cancelRequest", "params": {"id": 1}}))
            # A later error response confirms the socket consumed the cancellation.
            a.send("invalid json")
            assert json.loads(a.recv(2))["error"]["code"] == -32700
            drain(server, 2)
            assert json.loads(b.recv(2))["id"] == 1
            assert calls == ["keep"]
