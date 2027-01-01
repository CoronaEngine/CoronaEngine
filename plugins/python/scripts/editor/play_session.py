"""In-process editor Play.

The editor keeps one project open; Play saves it, closes the editor scene, and hands the
same process to a ``GameRuntime``. Stop tears the game down, closes its project and reopens
the saved editor project. There is no second process and no second CEF page.

Scene destroy/create are structural ECS operations: the old scene's destroy must reach a
frame boundary before the next scene can be created. A signal handler runs inside one host
frame, so close and reopen are split across frames by the small state machine below.
"""
from __future__ import annotations

import logging

from editor import operations as editor_operations
from game import runtime as game_runtime
from shared import project_service
from shared import signals
from shared.errors import BridgeError

logger = logging.getLogger("play")

# Structural destroy needs to cross a frame boundary before the next scene can be
# created; wait a few host frames to let it land.
_SETTLE_FRAMES = 10


class PlaySession:
    def __init__(self, *, current_project=None, save_project=None, close_project=None,
                 open_project=None, game_factory=None, set_input_mode=None):
        self._current = current_project or project_service.current
        self._save = save_project or project_service.save_project
        self._close = close_project or project_service.close_project
        self._open = open_project or project_service.open_project
        self._game_factory = game_factory or (
            lambda: game_runtime.GameRuntime(gameplay_mode=game_runtime.EDITOR_PLAY))
        self._set_input_mode = set_input_mode or game_runtime._native_set_input_mode
        self.game = None
        self.project_path = None
        self.active = False
        self.error = None
        self._state = "idle"
        self._wait = 0
        self._journal = None

    def register(self):
        signals.register("editor.play", self.enter)
        signals.register("editor.stop", self.exit)
        signals.register("editor.play_state", lambda payload: self.info())

    # ---- lifecycle -----------------------------------------------------
    def enter(self, payload=None):
        if self.active:
            return self.info()
        current = self._current()
        if not current:
            raise BridgeError("NO_ACTIVE_PROJECT", "No project is open")
        path = current["project_path"]
        self._journal = project_service.operation_session()
        try:
            self._save()
        except Exception as error:
            code = getattr(error, "code", "SERVICE_FAILED")
            raise BridgeError(code, str(error)) from error
        try:
            self._close()
        except Exception as error:
            logger.exception("event=play.close_failed project=%s", path)
            try:
                self._open(path)
            except Exception:
                logger.exception("event=play.restore_open_failed project=%s", path)
            raise BridgeError(getattr(error, "code", "SERVICE_FAILED"), str(error)) from error
        self.game = None
        self.project_path = path
        self.active = True
        self.error = None
        editor_operations.record(self._journal, "project", "play.start", {}, status="queued")
        self._state = "starting"
        self._wait = _SETTLE_FRAMES
        logger.info("event=play.starting project=%s", path)
        return self.info()

    def exit(self, payload=None):
        if not self.active:
            return self.info()
        game = self.game
        self.game = None
        if game is not None:
            try:
                game.stop()
            except Exception:
                logger.exception("event=play.stop_failed project=%s", self.project_path)
        try:
            self._set_input_mode(game_runtime.UI)
        except Exception:
            logger.exception("event=play.input_mode_failed")
        if game is not None:
            try:
                self._close()
            except Exception:
                logger.exception("event=play.close_failed project=%s", self.project_path)
        # A starting session already closed the editor project; only a running game has one.
        self.active = True
        editor_operations.record(self._journal, "project", "play.stop", {}, status="queued")
        self._state = "stopping"
        self._wait = _SETTLE_FRAMES
        logger.info("event=play.stopping project=%s", self.project_path)
        return self.info()

    def update(self):
        if not self.active:
            return
        if self._state == "playing":
            if self.game is not None:
                self.game.update()
            return
        if self._wait > 0:
            self._wait -= 1
            return
        if self._state == "starting":
            self._start_game()
        elif self._state in ("stopping", "restoring"):
            self._reopen_editor()

    def shutdown(self):
        """Stop Play while the host is exiting; do not reopen the editor project."""
        if not self.active:
            return
        game = self.game
        self.active = False
        self.game = None
        self._state = "idle"
        if game is not None:
            try:
                game.stop()
            except Exception:
                logger.exception("event=play.shutdown_stop_failed")
        try:
            self._set_input_mode(game_runtime.UI)
        except Exception:
            logger.exception("event=play.shutdown_input_mode_failed")
        try:
            self._close()
        except Exception:
            logger.exception("event=play.shutdown_close_failed")

    # ---- frame steps ---------------------------------------------------
    def _start_game(self):
        game = None
        try:
            game = self._game_factory()
            game.prepare(self.project_path)
            game.start(self.project_path)
            if getattr(game, "error", None):
                raise BridgeError("SERVICE_FAILED", str(game.error))
            game.set_ui_mode(False)
        except Exception as error:
            editor_operations.record(self._journal, "project", "play.start", {},
                                     status="failed", error=str(error))
            logger.exception("event=play.start_failed project=%s detail=%s",
                             self.project_path, error)
            if game is not None:
                try:
                    game.stop()
                except Exception:
                    logger.exception("event=play.start_cleanup_failed")
            try:
                self._close()
            except Exception:
                logger.exception("event=play.failure_close_failed")
            try:
                self._set_input_mode(game_runtime.UI)
            except Exception:
                logger.exception("event=play.input_mode_failed")
            self.game = None
            self.error = str(error)
            self._state = "restoring"
            self._wait = _SETTLE_FRAMES
            return
        self.game = game
        self.error = None
        self._state = "playing"
        logger.info("event=play.started project=%s", self.project_path)

    def _reopen_editor(self):
        try:
            self._open(self.project_path)
        except Exception as error:
            self.error = str(error)
            logger.exception("event=play.reopen_failed project=%s", self.project_path)
        self.active = False
        self.game = None
        self._state = "idle"
        logger.info("event=play.stopped project=%s", self.project_path)

    # ---- status --------------------------------------------------------
    def info(self):
        game_info = {}
        if self.game is not None:
            try:
                game_info = self.game.info() or {}
            except Exception:
                logger.exception("event=play.info_failed")
        state = self._state
        if state == "playing":
            state = game_info.get("state") or state
        return {
            "active": self.active,
            "project": self.project_path,
            "scene": game_info.get("scene"),
            "modules": game_info.get("modules", 0),
            "error": self.error or game_info.get("error"),
            "state": state,
        }
