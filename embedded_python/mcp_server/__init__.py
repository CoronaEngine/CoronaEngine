"""MCP surface for the embedded scene SDK.

The server runs inside the engine's Python host (opt-in, see ``host/mcp.py``) and exposes the
dynamic registry as MCP tools. It reaches the scene only through ``bridge.call`` - the same
contract editor scripts use through ``CoronaEngine.scene.*`` - never through the native module
directly.
"""

__all__ = ["build_server", "TOOL_NAMES"]


def __getattr__(name):
    # Importing the package must stay cheap and must not require fastmcp: the engine runs without
    # the MCP server unless it is asked for one.
    if name in ("build_server", "TOOL_NAMES"):
        from mcp_server import server

        return getattr(server, name)
    raise AttributeError(f"module {__name__!r} has no attribute {name!r}")
