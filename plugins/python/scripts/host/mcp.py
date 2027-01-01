"""Start the MCP server inside the engine's Python host.

Opt in from the editor toolbar or at startup via ``CORONA_MCP``. The editor serves it over HTTP on the
loopback interface, because the embedded host redirects ``sys.stdout`` and the engine's own C++
logs share the console: a stdio transport would have no clean protocol stream. Stdio remains
available for harnesses that own the process's stdio (``CORONA_MCP_TRANSPORT=stdio``).

The server runs on a daemon thread, so the host loop keeps running and the engine keeps ticking;
a missing ``fastmcp`` installation logs one line and leaves the engine working.

The tools use generated reflection objects from that thread. The scene SDK accepts
calls from any thread (writes land on the next frame, reads come from published snapshots), and
the GIL serialises the Python side, so this does not need a second contract.
"""

import json
import logging
from pathlib import Path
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


def _publish_instance(url):
    import tempfile

    for key in ("CORONA_MCP_DISCOVERY", "CORONA_MCP_DISCOVERY_LOCAL"):
        directory = os.environ.get(key)
        if not directory:
            continue
        try:
            path = Path(directory) / f"{os.getpid()}.json"
            path.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.NamedTemporaryFile(mode="w", dir=directory, delete=False) as out:
                json.dump(dict(pid=os.getpid(), transport="http", url=url), out)
            Path(out.name).replace(path)
            return path
        except OSError:
            logger.warning("event=mcp.discovery_failed target=%s", key)
    return None


class HttpService:
    """One engine-wide listener. Imports and graceful shutdown stay off the editor loop."""

    def __init__(self):
        self.lock = threading.RLock()
        self.thread = self.server = None
        self.stopping = False
        self.error = ""
        self.url = ""

    def status(self):
        with self.lock:
            if self.thread is None:
                phase = "error" if self.error else "off"
            elif self.stopping:
                phase = "stopping"
            elif self.server and self.server.ready:
                phase = "on"
            else:
                phase = "starting"
            return dict(phase=phase, url=self.url, error=self.error)

    def start(self, environ=None, factory=None):
        with self.lock:
            if self.thread is not None:
                return self.thread
            host, port = endpoint(environ)
            self.url = f"http://{host if ':' not in host else '[' + host + ']'}:{port}/mcp"
            self.stopping = False
            self.error = ""
            thread = threading.Thread(target=self._serve, args=(host, port, factory or _build_server),
                                      name="corona-mcp", daemon=True)
            self.thread = thread
            try:
                thread.start()
            except Exception:
                self.thread = None
                raise
            return thread

    def stop(self):
        with self.lock:
            self.stopping = self.thread is not None
            if self.server:
                self.server.should_exit = True

    def _serve(self, host, port, factory):
        try:
            mcp = factory()
            import uvicorn
            app = mcp.http_app(path="/mcp", host_origin_protection="auto", allowed_hosts=[host])
            url = self.url

            class Listener(uvicorn.Server):
                marker = None
                ready = False

                async def startup(self, sockets=None):
                    await super().startup(sockets=sockets)
                    if self.started:
                        self.marker = _publish_instance(url)
                        self.ready = True

            server = Listener(uvicorn.Config(
                app, host=host, port=port, lifespan="on", ws="none",
                log_config=None, timeout_graceful_shutdown=2))
            with self.lock:
                if self.stopping:
                    return
                self.server = server
            try:
                server.run()
            finally:
                if server.marker:
                    try:
                        server.marker.unlink(missing_ok=True)
                    except OSError:
                        logger.warning("event=mcp.discovery_cleanup_failed", exc_info=True)
                if server.started:
                    from mcp_server.server import disconnect_clients
                    disconnect_clients()
            if not self.stopping:
                raise RuntimeError("MCP 服务意外退出")
        except (Exception, SystemExit) as exc:
            logger.exception("event=mcp.serve_failed url=%s", self.url)
            self.error = (f"MCP 无法监听 {self.url}，请检查端口是否被占用" if isinstance(exc, SystemExit)
                          else f"MCP 启动失败：{exc}")
        finally:
            with self.lock:
                self.thread = self.server = None


_http = HttpService()
_stdio = None


def status():
    if _stdio and _stdio.is_alive():
        return dict(phase="stdio", url="", error="")
    return _http.status()


def control(payload):
    action = payload.get("action", "status")
    if status()["phase"] != "stdio":
        if action == "start":
            _http.start()
        elif action == "stop":
            _http.stop()
    return status()


def start_from_environment(server_factory=None, environ=None):
    """Keep automatic startup and the standalone stdio harness opt-in."""
    global _stdio
    if not enabled(environ):
        return None
    name = transport(environ)
    if name == "http":
        return _http.start(environ, server_factory)
    if name != "stdio":
        logger.error("event=mcp.transport_unsupported transport=%s", name)
        return None
    try:
        server = (server_factory or _build_server)()
    except Exception:
        logger.exception("event=mcp.start_failed")
        return None

    def serve():
        server.run(transport="stdio", show_banner=False)

    _stdio = threading.Thread(target=_serve, args=(serve, name), name="corona-mcp", daemon=True)
    _stdio.start()
    return _stdio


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
