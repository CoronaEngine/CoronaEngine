"""The FastMCP server registers every tool and answers through them.

These tests are skipped when ``fastmcp`` is not installed: the engine ships without the MCP
server, and so does a plain checkout.
"""

import asyncio
import importlib.util

import pytest

pytestmark = pytest.mark.skipif(
    importlib.util.find_spec("fastmcp") is None, reason="fastmcp is not installed")

from fastmcp import Client

from host import native
from host import mcp as host_mcp
from mcp_server import tools


class FakeModule:
    def __init__(self, results=None):
        self.results = dict(results or {})
        self.calls = []
        self.__reflection__ = {"functions": self}

    def __getitem__(self, name):
        return lambda *args: self.invoke(name, *args)

    def invoke(self, name, *args):
        self.calls.append((name, args))
        return self.results.get(name)

    def __iter__(self):
        return iter(self.results)

    def should_stop(self):
        return False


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
            return [tool.name for tool in listed]

    assert set(asyncio.run(names())) == set(TOOL_NAMES)


def test_a_tool_answers_through_the_sdk_bridge():
    from mcp_server.server import build_server

    native.install(FakeModule(results={"scene.create": 5}))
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
    recorded = {}

    class FakeServer:
        def run(self, **kwargs):
            recorded.update(kwargs)

    class FakeThread:
        def __init__(self, target, args, name, daemon):
            self.target, self.args = target, args
            self.name, self.daemon = name, daemon

        def start(self):
            recorded["started"] = True
            self.target(*self.args)

    monkeypatch.setattr(host_mcp.threading, "Thread", FakeThread)
    for flag in ("1", "true", "YES", "On"):
        thread = host_mcp.start_from_environment(
            server_factory=FakeServer, environ={"CORONA_MCP": flag})
        assert thread is not None, flag
        assert thread.daemon is True
        assert thread.name == "corona-mcp"

    assert recorded["started"] is True
    assert recorded["transport"] == "http"
    assert recorded["host"] == "127.0.0.1"
    assert recorded["port"] == 8765
    assert recorded["show_banner"] is False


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

    assert host_mcp.start_from_environment(
        server_factory=broken, environ={"CORONA_MCP": "1"}) is None
    assert "event=mcp.start_failed" in caplog.text


def test_an_unsupported_transport_is_refused(caplog):
    class FakeServer:
        def run(self, **kwargs):
            raise AssertionError("must not run")

    assert host_mcp.start_from_environment(
        server_factory=FakeServer,
        environ={"CORONA_MCP": "1", "CORONA_MCP_TRANSPORT": "sse"}) is None
    assert "event=mcp.transport_unsupported" in caplog.text
