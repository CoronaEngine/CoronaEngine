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
import threading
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

# Set by `run()` when the host was launched for a game (CORONA_GAME_PROJECT). The editor
# class stays untouched; the loop picks the session by this flag.
_game_runtime = None
# In-process Play inside an editor launch. `None` when the host was launched as a game.
_play = None


def _shutdown_on_exit():
    # Importing this module must not shut anything down: only a runtime that was actually
    # started has state worth settling.
    if _game_runtime is not None:
        _game_runtime.stop()
    if _play is not None:
        _play.shutdown()
    if editor._runtime_initialized:
        editor.shutdown_runtime()


# The interpreter is never finalized, so cleanup has to happen on this path. shutdown_runtime
# is idempotent: the loop's own `finally` and this hook share one shutdown.
atexit.register(_shutdown_on_exit)


def run():
    """Initialize the runtime this launch asks for; returns immediately.

    A launch with ``CORONA_GAME_PROJECT`` becomes a game session: open that project, load its
    blueprints and register the three game signals. Otherwise the editor runtime starts.
    """
    global _game_runtime, _play

    import game_runtime

    project = game_runtime.game_project_from_environment()
    if project is not None:
        # 场景不能在 run() 里建：引擎系统还在启动，第一次 scene.create 会报 ShuttingDown。
        # prepare() 只登记工程与信号，第一帧再真正开工程。
        _game_runtime = game_runtime.GameRuntime()
        _game_runtime.prepare(project)
        logging.getLogger(__name__).info("event=game.run project=%s state=prepared", project)
        return

    editor.initialize_runtime()
    editor.start_runtime()

    from play_session import PlaySession

    _play = PlaySession()
    _play.register()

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


def _poll_project_animations():
    try:
        import project_service

        project_service.poll_animations()
    except Exception:
        logging.getLogger(__name__).exception("event=project.animation_poll_failed")


class _GameSession:
    """The loop's view of a game session: one update per frame, one shutdown path."""

    @staticmethod
    def update_runtime():
        _game_runtime.update()
        _poll_project_animations()

    @staticmethod
    def shutdown_runtime():
        _game_runtime.stop()
        return {
            "runtime_state": "stopped",
            "python_threads": [
                {
                    "name": thread.name,
                    "ident": thread.ident,
                    "daemon": thread.daemon,
                    "alive": thread.is_alive(),
                }
                for thread in threading.enumerate()
            ],
        }


class _EditorSession:
    """The loop's view of an editor launch: editor normally, game while Play is active."""

    @staticmethod
    def update_runtime():
        if _play is not None and _play.active:
            _play.update()
        else:
            editor.update_runtime()
        _poll_project_animations()

    @staticmethod
    def shutdown_runtime():
        if _play is not None:
            _play.shutdown()
        return editor.shutdown_runtime()


def _drain_signals():
    """Take one editor signal, run its handler and settle the result.

    This is the composition root for editor signals: `project_service` registers the names on
    import, and `signals` decides what they mean. Kept here so the runtime's own modules never
    import the archive or the bridge.
    """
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
        if _game_runtime is None:
            # Player Runtime intentionally has no editor blueprint service. In a
            # game launch project_service and GameRuntime already registered the
            # only signals a drain can receive.
            import blueprint_service  # noqa: F401  (registers blueprint.list/get/save/delete)
            import ui_service  # noqa: F401  (registers ui.load/render/save)
        import signals as editor_signals

        result = editor_signals.dispatch(name, json.loads(payload) if payload else {})
        native.signal_settle(request_id, True,
                             json.dumps(result, ensure_ascii=False, default=str))
    except Exception as error:
        code = getattr(error, "code", "SERVICE_FAILED")
        logging.getLogger(__name__).error(
            "event=editor.signal.failed name=%s code=%s request=%s detail=%s",
            name, code, request_id, error, exc_info=True)
        import signals as editor_signals

        native.signal_settle(request_id, False, json.dumps(
            editor_signals.failure_payload(error), ensure_ascii=False, default=str))


def loop():
    """Own the loop until the host asks it to stop; returns the shutdown snapshot."""

    if _game_runtime is not None:
        return host_loop.run_loop(
            _Host, _GameSession,
            phase=lambda name: None,
            drain=_drain_signals)

    return host_loop.run_loop(
        _Host, _EditorSession,
        phase=editor._set_native_runtime_phase,
        drain=_drain_signals)
