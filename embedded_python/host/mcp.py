"""Start the MCP server inside the engine's Python host.

Opt-in: the server runs only when ``CORONA_MCP`` is truthy. The editor serves it over HTTP on the
loopback interface, because the embedded host redirects ``sys.stdout`` and the engine's own C++
logs share the console: a stdio transport would have no clean protocol stream. Stdio remains
available for harnesses that own the process's stdio (``CORONA_MCP_TRANSPORT=stdio``).

The server runs on a daemon thread, so the host loop keeps running and the engine keeps ticking;
a missing ``fastmcp`` installation logs one line and leaves the engine working.

The tools reach the registry through ``bridge.call`` from that thread. The scene bridge accepts
calls from any thread (writes land on the next frame, reads come from published snapshots), and
the GIL serialises the Python side, so this does not need a second contract.
"""

import logging
import os
import threading

logger = logging.getLogger(__name__)

ENV_FLAG = "CORONA_MCP"
ENV_TRANSPORT = "CORONA_MCP_TRANSPORT"
ENV_HOST = "CORONA_MCP_HOST"
ENV_PORT = "CORONA_MCP_PORT"

DEFAULT_TRANSPORT = "http"
DEFAULT_HOST = "127.0.0.1"
DEFAULT_PORT = 8765
SUPPORTED_TRANSPORTS = ("http", "stdio")

_TRUTHY = frozenset({"1", "true", "yes", "on"})


def enabled(environ=None) -> bool:
    """True when ``CORONA_MCP`` asks for the server; anything else keeps it off."""
    environ = os.environ if environ is None else environ
    return str(environ.get(ENV_FLAG, "")).strip().lower() in _TRUTHY


def transport(environ=None) -> str:
    """Requested transport name; ``http`` is the default because the editor has no stdio stream."""
    environ = os.environ if environ is None else environ
    requested = str(environ.get(ENV_TRANSPORT, DEFAULT_TRANSPORT)).strip().lower()
    return requested or DEFAULT_TRANSPORT


def endpoint(environ=None) -> tuple[str, int]:
    """(host, port) for the HTTP transport. A malformed port falls back to the default."""
    environ = os.environ if environ is None else environ
    host = str(environ.get(ENV_HOST, DEFAULT_HOST)).strip() or DEFAULT_HOST
    raw = str(environ.get(ENV_PORT, "")).strip()
    if not raw:
        return host, DEFAULT_PORT
    try:
        port = int(raw)
    except ValueError:
        logger.error("event=mcp.port_invalid value=%s", raw)
        return host, DEFAULT_PORT
    if not 1 <= port <= 65535:
        logger.error("event=mcp.port_out_of_range value=%s", raw)
        return host, DEFAULT_PORT
    return host, port


def start_from_environment(server_factory=None, environ=None):
    """Start the server when enabled. Returns the thread, or None when it did not start."""
    if not enabled(environ):
        return None

    factory = server_factory or _build_server
    try:
        server = factory()
    except Exception:
        # The MCP face is optional: a missing dependency or a broken tool module must not take
        # the editor down with it.
        logger.exception("event=mcp.start_failed")
        return None

    name = transport(environ)
    if name not in SUPPORTED_TRANSPORTS:
        logger.error("event=mcp.transport_unsupported transport=%s", name)
        return None

    if name == "http":
        host, port = endpoint(environ)

        def serve():
            server.run(transport="http", host=host, port=port, show_banner=False)

        logger.info("event=mcp.started transport=http url=http://%s:%d/mcp", host, port)
    else:
        def serve():
            server.run(transport="stdio", show_banner=False)

        logger.info("event=mcp.started transport=stdio")

    thread = threading.Thread(target=_serve, args=(serve, name), name="corona-mcp", daemon=True)
    thread.start()
    return thread


def _build_server():
    _prepare_windows_pywin32()
    from mcp_server.server import build_server

    return build_server()


def _prepare_windows_pywin32():
    """`mcp`'s stdio helpers import pywin32; the embedded runtime does not run .pth files."""
    import sys

    if sys.platform != "win32":
        return
    try:
        import pywin32_bootstrap  # noqa: F401  # extends sys.path for win32api/pywintypes
    except Exception:
        logger.debug("event=mcp.pywin32_bootstrap_failed", exc_info=True)


def _serve(serve, name):
    try:
        serve()
    except Exception:
        logger.exception("event=mcp.serve_failed transport=%s", name)
