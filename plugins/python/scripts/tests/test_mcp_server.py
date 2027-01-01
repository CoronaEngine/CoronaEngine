"""The FastMCP server registers every tool and answers through them.

These tests are skipped when ``fastmcp`` is not installed: the engine ships without the MCP
server, and so does a plain checkout.
"""

import asyncio
import importlib.util
from types import SimpleNamespace

import pytest

pytestmark = pytest.mark.skipif(
    importlib.util.find_spec("fastmcp") is None, reason="fastmcp is not installed")

from fastmcp import Client

from host import native
from host import mcp as host_mcp


@pytest.fixture(autouse=True)
def clean_native():
    native.reset()
    yield
    native.reset()


def test_the_server_registers_every_tool():
    from mcp_server.server import TOOL_NAMES, build_server

    server = build_server()

    async def names():
        async with Client(server) as client:
            listed = await client.list_tools()
            return {tool.name: tool.input_schema if hasattr(tool, "input_schema") else tool.inputSchema
                    for tool in listed}

    schemas = asyncio.run(names())
    assert set(schemas) == set(TOOL_NAMES)
    assert set(schemas["actor_set_transform"]["required"]) == {"scene", "actor"}
    assert set(schemas["actor_set_transform"]["properties"]) == {
        "scene", "actor", "position", "rotation", "scale", "lease_id"}
    assert {"edit_status", "edit_begin", "edit_renew", "edit_finish"} <= schemas.keys()
    assert schemas["scene_create"]["properties"]["name"]["default"] == ""


def test_a_tool_answers_through_sdk_reflection():
    from mcp_server.server import build_server

    native.install(SimpleNamespace(engine=SimpleNamespace(create_scene=lambda name: SimpleNamespace(id=5))))
    server = build_server()

    async def call():
        async with Client(server) as client:
            return await client.call_tool("scene_create", {"name": "main"})

    result = asyncio.run(call())
    assert result.data == 5


def test_the_server_is_off_unless_the_environment_asks():
    assert host_mcp.enabled({}) is False
    assert host_mcp.start_from_environment(environ={}) is None


def test_a_truthy_flag_serves_http_by_default(monkeypatch):
    service = host_mcp.HttpService()
    monkeypatch.setattr(host_mcp, "_http", service)
    calls = []
    monkeypatch.setattr(service, "start", lambda env, factory: calls.append(host_mcp.endpoint(env)))
    for flag in ("1", "true", "YES", "On"):
        host_mcp.start_from_environment(environ={"CORONA_MCP": flag})
    assert calls == [("127.0.0.1", 8765)] * 4


def test_discovery_falls_back_when_user_directory_is_unusable(monkeypatch, tmp_path):
    blocked = tmp_path / "file"
    blocked.write_text("not a directory")
    monkeypatch.setenv("CORONA_MCP_DISCOVERY", str(blocked))
    monkeypatch.setenv("CORONA_MCP_DISCOVERY_LOCAL", str(tmp_path / "local"))
    marker = host_mcp._publish_instance("http://127.0.0.1:8765/mcp")
    assert marker.parent == tmp_path / "local"
    assert blocked.read_text() == "not a directory"


def test_http_toggle_restarts_same_port_and_reports_bind_failure(monkeypatch, tmp_path):
    import json
    import os
    import socket
    import time

    service = host_mcp.HttpService()
    monkeypatch.setattr(host_mcp, "_http", service)
    monkeypatch.setenv("CORONA_MCP_HOST", "127.0.0.1")
    monkeypatch.setenv("CORONA_MCP_DISCOVERY", str(tmp_path))
    marker = tmp_path / f"{os.getpid()}.json"
    monkeypatch.delenv("CORONA_MCP", raising=False)
    with socket.socket() as occupied:
        occupied.bind(("127.0.0.1", 0))
        occupied.listen()
        port = occupied.getsockname()[1]
        monkeypatch.setenv("CORONA_MCP_PORT", str(port))
        worker = service.start()
        worker.join(10)
        assert host_mcp.status()["phase"] == "error"
        assert not marker.exists()
    for _ in range(2):
        host_mcp.control({"action": "start"})
        worker = service.thread
        try:
            assert worker is not None and worker.daemon
            assert service.start() is worker
            deadline = time.monotonic() + 10
            while host_mcp.status()["phase"] == "starting" and time.monotonic() < deadline:
                time.sleep(.02)
            assert host_mcp.status()["phase"] == "on"
            assert json.loads(marker.read_text()) == {
                "pid": os.getpid(), "transport": "http", "url": f"http://127.0.0.1:{port}/mcp"}
            with socket.create_connection(("127.0.0.1", port), timeout=1):
                pass
        finally:
            host_mcp.control({"action": "stop"})
            if worker:
                worker.join(10)
        assert host_mcp.status()["phase"] == "off"
        assert not marker.exists()
        with pytest.raises(OSError):
            socket.create_connection(("127.0.0.1", port), timeout=1)


def test_stdio_stays_available_for_harnesses(monkeypatch):
    recorded = {}

    class FakeServer:
        def run(self, **kwargs):
            recorded.update(kwargs)

    class InlineThread:
        def __init__(self, target, args, name, daemon):
            self.target, self.args, self.daemon, self.name = target, args, daemon, name

        def start(self):
            self.target(*self.args)

    monkeypatch.setattr(host_mcp.threading, "Thread", InlineThread)
    monkeypatch.setattr(host_mcp, "_stdio", None)
    host_mcp.start_from_environment(
        server_factory=FakeServer,
        environ={"CORONA_MCP": "1", "CORONA_MCP_TRANSPORT": "stdio"})

    assert recorded == {"transport": "stdio", "show_banner": False}


def test_the_http_endpoint_is_configurable():
    assert host_mcp.endpoint({}) == ("127.0.0.1", 8765)
    assert host_mcp.endpoint({"CORONA_MCP_HOST": "0.0.0.0", "CORONA_MCP_PORT": "9000"}) == (
        "0.0.0.0", 9000)
    assert host_mcp.endpoint({"CORONA_MCP_PORT": "not-a-port"}) == ("127.0.0.1", 8765)
    assert host_mcp.endpoint({"CORONA_MCP_PORT": "70000"}) == ("127.0.0.1", 8765)


def test_a_broken_server_factory_does_not_stop_the_editor(caplog):
    def broken():
        raise RuntimeError("fastmcp missing")

    service = host_mcp.HttpService()
    service.start(factory=broken).join(5)
    assert service.status()["phase"] == "error"
    assert "event=mcp.serve_failed" in caplog.text


def test_an_unsupported_transport_is_refused(caplog):
    class FakeServer:
        def run(self, **kwargs):
            raise AssertionError("must not run")

    assert host_mcp.start_from_environment(
        server_factory=FakeServer,
        environ={"CORONA_MCP": "1", "CORONA_MCP_TRANSPORT": "sse"}) is None
    assert "event=mcp.transport_unsupported" in caplog.text


def test_client_can_reserve_renew_and_finish_on_one_connection(tmp_path, monkeypatch):
    from shared import project_service
    from mcp_server.server import build_server
    monkeypatch.setattr(project_service, "_project", {"root": tmp_path, "scene": 1})

    async def exercise():
        async with Client(build_server()) as client:
            status = (await client.call_tool("edit_status", {"scene": 1})).data
            args = {"session": status["session"]}
            claim = (await client.call_tool("edit_begin", {**args, "domain": "ui",
                                                        "target": {"documentId": "ui"}})).data
            args["lease_id"] = claim["leaseId"]
            assert (await client.call_tool("edit_renew", args)).data["ttl"] == 30
            assert (await client.call_tool("edit_finish", args)).data
            status = (await client.call_tool("edit_status", {"scene": 1})).data
            assert not status["active"]
            assert [row["action"] for row in status["recent"]] == ["edit.begin", "edit.end"]
    asyncio.run(exercise())


def test_one_sdk_signature_drives_mcp_and_blueprint():
    from mcp_server.server import build_server

    class Actor:
        id = 4
        visible = SimpleNamespace(__reflection__=dict(kind="property", owner="Actor", type="bool", writable=True))

        def wave(self, clip, blend=0.25):
            self.received = (clip, blend)

        wave.__reflection__ = dict(kind="method", owner="Actor", parameter_types=("string", "double"),
                                   return_type="void")
        wave.__metadata__ = {"mcp_scope": "animation"}

        def private(self): ...
        private.__reflection__ = dict(kind="method", owner="Actor", parameter_types=(), return_type="void")
        private.__metadata__ = {"editor": False, "mcp_scope": "animation"}

        def graph_only(self): ...
        graph_only.__reflection__ = private.__reflection__
        graph_only.__metadata__ = {"mcp": False, "mcp_scope": "animation"}

        def no_scope(self): ...
        no_scope.__reflection__ = private.__reflection__

        def agent_only(self): ...
        agent_only.__reflection__ = private.__reflection__
        agent_only.__metadata__ = {"blueprint": False, "mcp_scope": "animation"}

    actor = Actor()
    actor.visible = True
    world = SimpleNamespace(actor_by_id=lambda key: actor if key == 4 else None)
    native.install(SimpleNamespace(Actor=Actor, scene=SimpleNamespace(get=lambda scene: world),
                                   __reflection__={"functions": {}}))

    async def exercise():
        async with Client(build_server()) as client:
            listed = await client.list_tools()
            schemas = {t.name: t.input_schema if hasattr(t, "input_schema") else t.inputSchema for t in listed}
            assert {"actor_wave", "actor_agent_only", "actor_get_visible", "actor_set_visible"} <= schemas.keys()
            assert {"actor_private", "actor_no_scope", "actor_graph_only", "camera_create"}.isdisjoint(schemas)
            assert set(schemas["actor_wave"]["required"]) == {"scene", "actor", "clip"}
            assert schemas["actor_wave"]["properties"]["blend"]["default"] == 0.25
            nodes = {n["type"]: n for n in (await client.call_tool("blueprint_catalog", {})).data["nodes"]}
            assert "sdk.Actor.graph_only" in nodes
            assert "sdk.Actor.private" not in nodes and "sdk.Actor.agent_only" not in nodes
            assert nodes["sdk.Actor.wave"]["inputs"][2]["default"] == 0.25
            args = {"scene": 1, "actor": 4}
            assert (await client.call_tool("actor_get_visible", args)).data is True
            await client.call_tool("actor_wave", dict(args, clip="hi"))
            assert actor.received == ("hi", 0.25)
        Actor.wave.__metadata__["mcp"] = False
        async with Client(build_server()) as client:
            assert "actor_wave" not in {t.name for t in await client.list_tools()}

    asyncio.run(exercise())


def test_widget_tools_round_trip_with_lease_and_undo(tmp_path, monkeypatch):
    from shared import project_service
    from shared import signals
    from ui import service as ui_service  # noqa: F401 - register the same UI signals as host.bootstrap
    from mcp_server.server import build_server

    monkeypatch.setattr(project_service, "_project", {"root": tmp_path, "scene": 1})

    async def exercise():
        async with Client(build_server()) as client:
            async def call(name, **args):
                return (await client.call_tool(name, args)).data

            schema = await call("ui_get_schema")
            assert schema == signals.dispatch("ui.load", {})["schema"]
            assert set(schema["widgets"]) == {"box", "text", "image", "button"}
            state = await call("ui_load")
            assert state["document"] is None
            session = state["session"]
            claim = await call("edit_begin", session=session, domain="ui", target={"documentId": "ui"})
            lease = claim["leaseId"]
            try:
                auth = dict(session=session, lease_ids=[lease])
                created = await call("ui_create_widget", **auth, revision=state["revision"],
                                     widget_type="text", properties={"text": "Score", "bindSlot": "score",
                                                                     "rect": {"x": 22}})
                assert created["saved"]
                assert created["widget"]["rect"] == dict(schema["widgets"]["text"]["defaults"]["rect"], x=22)
                target = dict(auth, widget_id=created["widget_id"])
                changed = await call("ui_update_widget", **target, revision=created["revision"],
                                     changes={"rect": {"y": 15}, "style": {"fontSize": 28}, "bindSlot": None})
                assert changed["widget"]["rect"]["x"] == 22 and changed["widget"]["rect"]["y"] == 15
                assert "bindSlot" not in changed["widget"]
                html = (tmp_path / "ui/index.html").read_text(encoding="utf8")
                assert "font-size:28px" in html
                assert "Score" in (await call("ui_render"))["html"]
                draft = (await call("ui_load"))["document"]
                draft["screens"][0]["widgets"][0]["text"] = "Draft only"
                assert "Draft only" in (await call("ui_render", document=draft))["html"]
                assert (tmp_path / "ui/index.html").read_text(encoding="utf8") == html
                deleted = await call("ui_delete_widget", **target, revision=changed["revision"])
                assert not (await call("ui_load"))["document"]["screens"][0]["widgets"]
                await call("document_undo", **auth, transaction_id=deleted["transactionId"],
                           history_key=deleted.get("historyKey"))
                assert (await call("ui_load"))["revision"] == changed["revision"]
            finally:
                await call("edit_finish", session=session, lease_id=lease)

    asyncio.run(exercise())
