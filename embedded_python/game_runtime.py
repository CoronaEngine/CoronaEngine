"""The game session: open the project, load blueprints, feed input, tick every frame.

The game page (CEF) sends one input-state payload per frame through the editor signal
channel; this module turns the state into key edges for the executor. Editor services are
untouched: game mode only registers three extra signal names.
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

logger = logging.getLogger("game")

GAME_SIGNAL_NAMES = ("game.input", "game.quit", "game.info")


def game_project_from_environment():
    """The project a game launch should open, or ``None`` for an editor launch."""
    value = os.environ.get("CORONA_GAME_PROJECT", "").strip()
    return value or None


class GameRuntime:
    def __init__(self, *, call=None, open_project=None, context_factory=None,
                 runtime_factory=None, clock=None):
        self._call = call or bridge.call
        self._open_project = open_project or project_service.open_project
        self._make_context = context_factory or (
            lambda scene: blueprint_runtime.BridgeContext(scene, call=self._call))
        self._make_runtime = runtime_factory or (
            lambda ctx: blueprint_runtime.BlueprintRuntime(ctx))
        self._clock = clock or time.perf_counter
        self.project_path = None
        self.scene = None
        self.modules = 0
        self.error = None
        self.ctx = None
        self.runtime = None
        self.started_at = None
        self._keys = set()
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
        signals.register("game.input", self.apply_input)
        signals.register("game.quit", self.quit)
        signals.register("game.info", lambda payload: self.info())

    def info(self):
        return {"project": self.project_path, "scene": self.scene,
                "modules": self.modules, "error": self.error}

    def stop(self):
        if self.runtime is not None:
            self.runtime.clear()
        self.runtime = None
        self._keys = set()
        logger.info("event=game.stopped project=%s", self.project_path)

    # ---- frame ---------------------------------------------------------
    def update(self):
        """Start on the first frame if needed, then advance one frame."""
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
        now = self._clock()
        dt = 0.0 if self._last is None else now - self._last
        self._last = now
        self.runtime.tick(min(dt, 0.1))

    def apply_input(self, payload):
        """Diff the page's held-key state into key_down / key_up edges."""
        if self.runtime is None or not isinstance(payload, dict):
            return {}
        keys = payload.get("keys")
        if not isinstance(keys, list):
            return {}
        current = {str(key) for key in keys}
        pressed = current - self._keys
        released = self._keys - current
        self._keys = current
        for code in sorted(pressed):
            self.runtime.key_down({"code": code})
        for code in sorted(released):
            self.runtime.key_up({"code": code})
        return {}

    def quit(self, payload=None):
        logger.info("event=game.quit project=%s", self.project_path)
        try:
            self._call("engine.exit")
        except Exception:
            logger.exception("event=game.quit_failed")
        return {}
