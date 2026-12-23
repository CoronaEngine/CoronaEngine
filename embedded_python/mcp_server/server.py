"""Register the reflected scene tools for the HTTP and stdio MCP transports."""

import logging

from fastmcp import FastMCP

from mcp_server import tools

logger = logging.getLogger(__name__)

SERVER_NAME = "corona-engine"

INSTRUCTIONS = (
    "CoronaEngine scene control. Tools map to the engine's scene SDK: reads answer from the "
    "engine's published state, writes are queued and land on the next engine frame. Ids come "
    "from the tools that create the objects (scene_create, actor_create, camera_create, "
    "model_import); destroy tools take those ids back."
)


def build_server() -> FastMCP:
    """Create a server with every tool from :mod:`mcp_server.tools` registered."""
    server = FastMCP(SERVER_NAME, instructions=INSTRUCTIONS)
    for tool in tools.TOOLS:
        server.add_tool(tool)
    return server


TOOL_NAMES = tuple(tool.__name__ for tool in tools.TOOLS)
