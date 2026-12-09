"""The game session: open the project, load blueprints, feed input, tick every frame.

Input comes from the engine's game input queue (SDL, gameplay mode) or from the Web page
(UI mode). The page never sees gameplay keys; the queue never sees UI keys.
"""
from __future__ import annotations

import logging
import os
import time
from pathlib import Path

import blueprint_runtime
import bridge
import project_service
import signals
from host import native

logger = logging.getLogger("game")

GAME_SIGNAL_NAMES = ("game.info", "game.quit", "game.menu")

GAMEPLAY = 0
UI = 1


def game_project_from_environment():
    """The project a game launch should open, or ``None`` for an editor launch."""
    value = os.environ.get("CORONA_GAME_PROJECT", "").strip()
    return value or None


def _native_take_input():
    module = native.load()
    if module is None or not hasattr(module, "input_take"):
        return []
    return module.input_take()


def _native_set_input_mode(mode):
    module = native.load()
    if module is not None and hasattr(module, "input_mode"):
        module.input_mode(mode)


class GameRuntime:
    def __init__(self, *, call=None, open_project=None, context_factory=None,
                 runtime_factory=None, clock=None, take_input=None, set_input_mode=None):
        self._call = call or bridge.call
        self._open_project = open_project or project_service.open_project
        self._make_context = context_factory or (
            lambda scene: blueprint_runtime.BridgeContext(scene, call=self._call))
        self._make_runtime = runtime_factory or (
            lambda ctx: blueprint_runtime.BlueprintRuntime(ctx))
        self._clock = clock or time.perf_counter
        self._take_input = take_input or _native_take_input
        self._set_input_mode = set_input_mode or _native_set_input_mode
        self.project_path = None
        self.scene = None
        self.modules = 0
        self.error = None
        self.ctx = None
        self.runtime = None
        self.started_at = None
        self.ui_mode = False
        self.mouse = {"x": 0.0, "y": 0.0, "dx": 0.0, "dy": 0.0, "button": ""}
        self._last = None
        self._attempts = 0

    # ---- lifecycle -----------------------------------------------------
    def prepare(self, project_path):
        """Record the project and register the game signals.

        The scene cannot be created during ``main.run``: the engine's systems are still
        starting and the first ``scene.create`` reports ``ShuttingDown``. The first frame
        retries until the engine accepts commands.
        """
        self.project_path = str(project_path)
        self._register_signals()
        logger.info("event=game.prepared project=%s", self.project_path)

    def start(self, project_path):
        """Open the project and load its blueprints; failures are reported, not raised."""
        self.project_path = str(project_path)
        try:
            opened = self._open_project(self.project_path)
            self.scene = opened.get("scene")
            self.ctx = self._make_context(self.scene)
            self.runtime = self._make_runtime(self.ctx)
            self.modules = self.runtime.load(Path(self.project_path) / "blueprints")
            self.runtime.start()
            self.started_at = self._clock()
            self._last = self.started_at
            self._register_signals()
            logger.info("event=game.started project=%s scene=%s modules=%d",
                        self.project_path, self.scene, self.modules)
        except Exception as error:
            self.error = str(error)
            logger.exception("event=game.start_failed project=%s detail=%s",
                             self.project_path, error)
        return self.info()

    def _register_signals(self):
        signals.register("game.info", lambda payload: self.info())
        signals.register("game.quit", self.quit)
        signals.register("game.menu", self.menu)

    def info(self):
        return {"project": self.project_path, "scene": self.scene,
                "modules": self.modules, "error": self.error, "ui": self.ui_mode}

    def stop(self):
        if self.runtime is not None:
            self.runtime.clear()
        self.runtime = None
        logger.info("event=game.stopped project=%s", self.project_path)

    # ---- frame ---------------------------------------------------------
    def update(self):
        """Start on the first frame if needed, drain input, then advance one frame."""
        if self.runtime is None and self.project_path is not None and self._attempts < 60:
            self._attempts += 1
            previous_error = self.error
            self.start(self.project_path)
            if self.runtime is None:
                transient = "ShuttingDown" in (self.error or "")
                if transient:
                    # 引擎还没起来：保留上一条消息，下一帧再试。
                    self.error = previous_error
                else:
                    self._attempts = 60  # 确定性失败：报出去，别每帧重试
                return
        if self.runtime is None:
            return
        events = list(self._take_input() or ())
        if events:
            logger.debug("event=game.input count=%d kinds=%s", len(events),
                        ",".join(str(item.get("kind")) for item in events if isinstance(item, dict)))
        for event in events:
            self.apply_event(event)
        now = self._clock()
        dt = 0.0 if self._last is None else now - self._last
        self._last = now
        self.runtime.tick(min(dt, 0.1))

    def apply_event(self, event):
        """One engine input event: keys drive blueprints, mouse state is kept for game code."""
        if not isinstance(event, dict) or self.runtime is None:
            return
        kind = event.get("kind")
        if kind in ("keyDown", "keyUp"):
            code = str(event.get("code") or "")
            if not code:
                return
            if kind == "keyDown":
                self.runtime.key_down({"code": code})
                if code == "Escape":
                    self.set_ui_mode(True)
            else:
                self.runtime.key_up({"code": code})
        elif kind == "mouse":
            self.mouse = {
                "x": float(event.get("x") or 0.0),
                "y": float(event.get("y") or 0.0),
                "dx": float(event.get("dx") or 0.0),
                "dy": float(event.get("dy") or 0.0),
                "button": str(event.get("button") or ""),
            }

    # ---- input ownership ----------------------------------------------
    def set_ui_mode(self, ui):
        """Hand input ownership to the Web page (menus, text fields) or back to the game."""
        self.ui_mode = bool(ui)
        try:
            self._set_input_mode(UI if self.ui_mode else GAMEPLAY)
        except Exception:
            logger.exception("event=game.input_mode_failed ui=%s", self.ui_mode)
        logger.info("event=game.ui_mode ui=%s", self.ui_mode)
        return {}

    def menu(self, payload):
        if not isinstance(payload, dict):
            return self.set_ui_mode(True)
        return self.set_ui_mode(bool(payload.get("open", True)))

    def quit(self, payload=None):
        logger.info("event=game.quit project=%s", self.project_path)
        try:
            self._call("engine.exit")
        except Exception:
            logger.exception("event=game.quit_failed")
        return {}
