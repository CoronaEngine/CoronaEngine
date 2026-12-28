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
    import project_service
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
