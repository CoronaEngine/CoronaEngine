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

from config.paths_config import get_engine_root


REPO_ROOT = get_engine_root()
if str(REPO_ROOT) not in sys.path:
    sys.path.append(str(REPO_ROOT))

from config.app_config import get_app_config
from host import loop as host_loop
from host import native, scene_events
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
    if _game_runtime is not None and not _game_runtime.exiting:
        _game_runtime.stop(scene_alive=False)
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

    from game import runtime as game_runtime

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

    from editor.play_session import PlaySession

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
        from shared import project_service

        project_service.poll_animations()
    except Exception:
        logging.getLogger(__name__).exception("event=project.animation_poll_failed")


class _GameSession:
    """The loop's view of a game session: one update per frame, one shutdown path."""

    @staticmethod
    def update_runtime():
        if _game_runtime.exiting or native.require().engine.state().should_exit:
            return
        try:
            _game_runtime.update()
            scene_events.dispatch()
            _poll_project_animations()
        except ReferenceError:
            # A window close can invalidate weak scene handles during this frame.
            if not native.require().engine.state().should_exit:
                raise

    @staticmethod
    def shutdown_runtime():
        scene_events.clear()
        if not _game_runtime.exiting:
            _game_runtime.stop(scene_alive=False)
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
        try:
            if _play is not None and _play.active:
                _play.update()
            else:
                editor.update_runtime()
            scene_events.dispatch()
            _poll_project_animations()
        except ReferenceError:
            # Closing the host can retire the active scene mid-frame, as in _GameSession.
            if not native.require().engine.state().should_exit:
                raise

    @staticmethod
    def shutdown_runtime():
        from host import mcp
        mcp.control({"action": "stop"})
        scene_events.clear()
        if _play is not None:
            _play.shutdown()
        return editor.shutdown_runtime()


def _dispatch_editor(method, params):
    # Service imports register their methods on the runtime thread.
    from shared import project_service  # noqa: F401
    from blueprint import service as blueprint_service  # noqa: F401
    from ui import service as ui_service  # noqa: F401
    from editor import operations as editor_operations  # noqa: F401
    from editor import chat as editor_chat  # noqa: F401
    from editor import package as editor_package  # noqa: F401
    from editor import scene as editor_scene  # noqa: F401
    from shared import signals

    return signals.dispatch(method, params)


def loop():
    """Run exactly one UI transport for the lifetime of this runtime."""
    from host.ui_rpc import UiRpc

    game = _game_runtime is not None
    if game:
        # The player payload excludes editor-only service modules.
        from shared import signals

        def dispatch(name, params):
            if _game_runtime.exiting or native.require().engine.state().should_exit:
                raise RuntimeError("Game is shutting down")
            return signals.dispatch(name, params)

        session = _GameSession
        phase = lambda name: None
    else:
        dispatch = _dispatch_editor
        session = _EditorSession
        phase = editor._set_native_runtime_phase

    with UiRpc(dispatch, game=game) as rpc:
        # Only bootstrap information crosses the native boundary.
        publish = native.require()._context.publish_ui_rpc_endpoint
        publish(f"{rpc.port}:{rpc.token}")
        try:
            return host_loop.run_loop(_Host, session, phase=phase, drain=rpc.drain)
        finally:
            publish("")
