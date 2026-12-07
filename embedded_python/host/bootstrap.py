"""Canonical embedded Python runtime bootstrap.

``main.py`` stays the host-facing import path, but runtime initialization belongs here so it is
not confused with an editor plugin or a traditional backend service. Importing this module is
side-effectful on purpose: it fixes ``sys.path``, configures logging and arms the shutdown hook
before ``run()`` is called.

There are exactly two entrypoints, because C++ resolves exactly two names: ``run`` and ``loop``.
"""

import atexit
import logging
import sys
from pathlib import Path


EDITOR_ROOT = Path(__file__).resolve().parents[1]
REPO_ROOT = EDITOR_ROOT.parent
if str(REPO_ROOT) not in sys.path:
    sys.path.append(str(REPO_ROOT))

from config.app_config import get_app_config
from host import loop as host_loop
from host import native
from host.lifecycle import CoronaEditor


app_config = get_app_config()
if str(app_config.paths.repo_root) not in sys.path:
    sys.path.append(str(app_config.paths.repo_root))

try:
    from host.logging import configure_logging

    configure_logging()
except Exception:
    import traceback as _tb

    _tb.print_exc()
    logging.basicConfig(
        level=logging.INFO,
        format="%(asctime)s [%(levelname)s] %(name)s [%(filename)s:%(lineno)d] %(message)s",
        force=True,
    )


editor = CoronaEditor


def _shutdown_on_exit():
    # Importing this module must not shut anything down: only a runtime that was actually
    # started has state worth settling.
    if editor._runtime_initialized:
        editor.shutdown_runtime()


# The interpreter is never finalized, so cleanup has to happen on this path. shutdown_runtime
# is idempotent: the loop's own `finally` and this hook share one shutdown.
atexit.register(_shutdown_on_exit)


def run():
    """Initialize and start the editor runtime; returns immediately."""

    editor.initialize_runtime()
    editor.start_runtime()

    # The MCP face is opt-in and optional; a broken server or a missing fastmcp must not stop the
    # editor from starting.
    try:
        from host import mcp as host_mcp

        host_mcp.start_from_environment()
    except Exception:
        logging.getLogger(__name__).exception("event=mcp.start_failed")

    logging.getLogger(__name__).info("event=runtime.started")


class _Host:
    """The one thing the loop needs from the host: its stop flag.

    Kept as a wrapper so a missing binding refuses with a code instead of surfacing as an
    ``AttributeError`` from inside the loop.
    """

    @staticmethod
    def should_stop():
        return native.should_stop()


def _drain_signals():
    """Take one editor signal, run its handler and settle the result.

    This is the composition root for editor signals: `project_service` registers the names on
    import, and `signals` decides what they mean. Kept here so the runtime's own modules never
    import the archive or the bridge.
    """
    # Module-level `logging` is shadowed by the `import logging` statements below; bind it here
    # so the first log line cannot raise UnboundLocalError after taking the request.
    import json
    import logging

    request = native.signal_take()
    if request is None:
        return
    request_id, name, payload = request
    logging.getLogger(__name__).info(
        "event=editor.signal.taken name=%s request=%s payload=%dB", name, request_id,
        len(payload or ""))
    try:
        import project_service  # noqa: F401  (registers project.open/save/import/close)
        import signals as editor_signals

        result = editor_signals.dispatch(name, json.loads(payload) if payload else {})
        native.signal_settle(request_id, True,
                             json.dumps(result, ensure_ascii=False, default=str))
    except Exception as error:
        code = getattr(error, "code", "SERVICE_FAILED")
        # A refusal that only reaches the page is invisible in the log, which is how two failed
        # imports left no trace at all.
        logging.getLogger(__name__).error(
            "event=editor.signal.failed name=%s code=%s request=%s detail=%s",
            name, code, request_id, error, exc_info=True)
        native.signal_settle(request_id, False, json.dumps({
            "code": code,
            "message": str(error),
        }, ensure_ascii=False))


def loop():
    """Own the loop until the host asks it to stop; returns the shutdown snapshot."""

    return host_loop.run_loop(
        _Host, editor,
        phase=editor._set_native_runtime_phase,
        drain=_drain_signals)
