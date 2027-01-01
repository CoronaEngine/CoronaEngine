"""The game session: open the project, load blueprints, feed input, tick every frame.

Input comes from the engine's game input queue (SDL, gameplay mode) or from the Web page
(UI mode). The page never sees gameplay keys; the queue never sees UI keys.

Gameplay itself lives in ``game_controller``: held keys move the player, mouse motion
turns the follow camera, E interacts with a nearby actor. Menus pause the session;
restart reopens the project; save/load persists the player and blueprint variables.
"""
from __future__ import annotations

import json
import logging
import math
import os
import time
from pathlib import Path

from blueprint import runtime as blueprint_runtime
from game import controller as game_controller
from game import paths as game_paths
from shared import project_service
from shared import signals
from host import native
from game.input_state import InputState

logger = logging.getLogger("game")

GAME_SIGNAL_NAMES = ("game.info", "game.quit", "game.menu", "game.restart",
                     "game.save", "game.load")

GAMEPLAY = 0
UI = 1
# In-process editor Play: SDL input is queued for the game *and* the editor page keeps
# receiving it, so the user can click Stop / press Shift+F5 while the game is running.
EDITOR_PLAY = 2

SAVE_FORMAT = "corona.game-save/1"
SAVE_FILE = "save.json"

_RUNTIME_GLOBALS = {"HANDLERS", "ctx", "event", "dt", "math", "random"}


def game_project_from_environment():
    """The project a game launch should open, or ``None`` for an editor launch."""
    value = os.environ.get("CORONA_GAME_PROJECT", "").strip()
    return value or None


def _native_take_input():
    module = native.load()
    if module is None or not hasattr(module, "input_take"):
        return []
    return module.input_take()


def _native_input_stats():
    module = native.load()
    if module is not None and hasattr(module, "input_stats"):
        return module.input_stats()
    return {}


def _native_set_input_mode(mode):
    module = native.load()
    if module is not None and hasattr(module, "input_mode"):
        module.input_mode(mode)


def _native_set_text_input(enabled):
    module = native.load()
    if module is not None and hasattr(module, "input_text"):
        module.input_text(enabled)


def _native_set_mouse(*args):
    module = native.load()
    if module is not None and hasattr(module, "input_mouse"):
        module.input_mouse(*args)


def _native_warp_mouse(x, y):
    module = native.load()
    if module is not None and hasattr(module, "input_warp"):
        module.input_warp(x, y)


def _is_saveable(name, value):
    if name.startswith("_") or name in _RUNTIME_GLOBALS:
        return False
    return isinstance(value, (bool, int, float, str))


class GameRuntime:
    def __init__(self, *, request_exit=None, open_project=None, close_project=None,
                 context_factory=None, runtime_factory=None, clock=None,
                 take_input=None, set_input_mode=None, set_text_input=None, config_loader=None,
                 controller_factory=None, scan_interval=0.5, reload_debounce=0.3,
                 watch_blueprints=True, gameplay_mode=GAMEPLAY, user_data_dir=None):
        self.exiting = False
        self._request_exit = request_exit or (lambda: native.require().engine.exit())
        self._open_project = open_project or project_service.open_project
        self._close_project = close_project or project_service.close_project
        self._make_context = context_factory or (
            lambda scene: blueprint_runtime.BlueprintContext(
                native.require().scene.get(scene), on_game_state=self._set_game_state,
                on_hud=self._set_hud, on_broadcast=self._broadcast))
        self._make_runtime = runtime_factory or (
            lambda ctx: blueprint_runtime.BlueprintRuntime(ctx))
        self._clock = clock or time.perf_counter
        self._take_input = take_input or _native_take_input
        self._set_input_mode = set_input_mode or _native_set_input_mode
        self._load_config = config_loader or game_controller.load_game_config
        self._make_controller = controller_factory or game_controller.PlayerController
        self.project_path = None
        self.scene = None
        self.modules = 0
        self.error = None
        self.ctx = None
        self.runtime = None
        self.controller = None
        self.target = None
        self.state = "playing"
        self.hud = {}
        self._broadcast_depth = 0
        self.triggers = []
        self.trigger_ids = []
        self.started_at = None
        self.ui_mode = False
        self.paused = False
        self.input = InputState(set_text_input or _native_set_text_input, _native_set_mouse,
                                _native_warp_mouse, _native_input_stats)
        self._bindings = game_controller.DEFAULT_BINDINGS
        self._last = None
        self._attempts = 0
        self._watch_blueprints = bool(watch_blueprints)
        self._gameplay_mode = int(gameplay_mode)
        self._user_data_dir = Path(user_data_dir) if user_data_dir is not None else None
        self._scan_interval = float(scan_interval)
        self._reload_debounce = float(reload_debounce)
        self._blueprint_snapshot = None
        self._blueprint_pending = None
        self._next_scan = 0.0

    @property
    def held_keys(self):
        return self.input.held_keys

    @property
    def mouse(self):
        return self.input.last_mouse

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
            config = self._read_config()
            options = (config or {}).get("input") or game_controller.input_options({})
            self._bindings = options["bindings"]
            self.input.mouse.mode = options["mouse_mode"]
            self.ctx.input = self.input
            self.runtime = self._make_runtime(self.ctx)
            self.modules = self.runtime.load(Path(self.project_path) / "blueprints")
            self.runtime.start()
            self._reset_blueprint_watch()
            self._load_controller(config)
            self.ctx.controller = self.controller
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

    def _read_config(self):
        try:
            config = self._load_config(self.project_path)
        except Exception as error:
            config = None
            logger.warning("event=game.config_failed project=%s detail=%s",
                           self.project_path, error)
        return config

    def _load_controller(self, config):
        if not config or not config.get("player") or self.ctx is None:
            self.controller = None
            return
        try:
            self.controller = self._make_controller(self.ctx, config)
            self.triggers = list(config.get("triggers") or [])
            self.trigger_ids = []
            for trigger in self.triggers:
                try:
                    target = self.ctx.actor(trigger["actor"])
                    if target is not None:
                        self.trigger_ids.append(self.ctx.scene.create_trigger(
                            target.id, trigger["radius"], trigger["name"]))
                except Exception:
                    logger.exception("event=game.trigger_create_failed actor=%s",
                                     trigger["actor"])
            logger.info("event=game.controller player=%s camera=%s",
                        config["player"], self.controller.camera_id)
        except Exception:
            self.controller = None
            logger.exception("event=game.controller_failed project=%s", self.project_path)

    def _register_signals(self):
        signals.register("game.info", lambda payload: self.info())
        signals.register("game.quit", self.quit)
        signals.register("game.menu", self.menu)
        signals.register("game.restart", self.restart)
        signals.register("game.save", self.save)
        signals.register("game.load", self.load)

    def info(self):
        state = self.controller.state() if self.controller is not None else None
        return {
            "project": self.project_path,
            "scene": self.scene,
            "modules": self.modules,
            "error": self.error,
            "ui": self.ui_mode,
            "paused": self.paused,
            "state": self.state,
            "prompt": self._prompt_text(),
            "hud": [{"slot": slot, "text": text} for slot, text in self.hud.items()],
            "player": None if state is None else {"x": state["x"], "y": state["y"],
                                                  "z": state["z"],
                                                  "grounded": state.get("grounded", True)},
            "view": None if state is None else {"yaw": state["yaw"], "pitch": state["pitch"]},
        }

    def _prompt_text(self):
        if self.state != "playing" or self.paused or self.target is None:
            return None
        codes = self._bindings["interact"]
        if not codes:
            return None
        label = codes[0].removeprefix("Key")
        return f"按 {label} 与 {self.target['name']} 交互"

    def stop(self, *, scene_alive=True):
        self.input.reset_devices()
        self.input.reset()
        if self.runtime is not None:
            self.runtime.clear()
        if scene_alive:
            self._clear_triggers()
        else:
            # Native window shutdown already owns scene and trigger teardown.
            self.trigger_ids = []
        self.runtime = None
        if self.ctx is not None:
            self.ctx.controller = None
        self.controller = None
        self.target = None
        self._blueprint_snapshot = None
        self._blueprint_pending = None
        logger.info("event=game.stopped project=%s", self.project_path)

    # ---- frame ---------------------------------------------------------
    def update(self):
        """Start on the first frame if needed, drain input, then advance one frame."""
        if self.exiting:
            return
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

        self._poll_blueprints()
        relative_at_start = self.input.mouse.mode == "relative"
        now = self._clock()
        self.input.dispatch_frame(now, self._take_input, self.apply_event, self.paused)
        if self.paused:
            # The engine rejects a move step longer than 50 ms. Do not accumulate
            # paused time into the first frame after resuming.
            self._last = None
            return

        dt = 0.0 if self._last is None else now - self._last
        self._last = now
        dt = min(dt, 0.05)
        if self.controller is not None:
            # Closing an absolute pointer overlay must not turn the camera.
            looking = relative_at_start and self.input.mouse.mode == "relative"
            look = self.input.mouse_delta if looking else (0.0, 0.0)
            if self.runtime.has_handlers("control"):
                self.runtime.control(dt, *look)
            else:
                keys = frozenset() if self.input.text_active else self.held_keys
                self.controller.update(dt, keys, *look)
            self._update_interaction()
        self._poll_animation_events()
        self._poll_trigger_events()
        self.runtime.tick(dt)

    def _reset_blueprint_watch(self):
        self._blueprint_snapshot = None
        self._blueprint_pending = None
        self._next_scan = self._clock() + self._scan_interval

    def _poll_blueprints(self):
        """Reload changed blueprint modules after a short write-settle debounce."""
        if not self._watch_blueprints or self.runtime is None or not self.project_path:
            return
        now = self._clock()
        if now < self._next_scan - 1e-9:
            return
        self._next_scan = now + self._scan_interval
        poll = getattr(self.runtime, "pending_changes", None)
        snapshot = poll() if poll else None
        if snapshot is None:
            self._blueprint_snapshot = self._blueprint_pending = None
            return
        if snapshot != self._blueprint_snapshot:
            self._blueprint_snapshot = snapshot
            self._blueprint_pending = now
        if self._blueprint_pending is None:
            return
        if now - self._blueprint_pending < self._reload_debounce:
            return
        self._blueprint_snapshot = self._blueprint_pending = None
        changed = self.runtime.reload_changed(snapshot)
        self.modules = len(self.runtime.modules)
        if changed:
            logger.info("event=game.blueprints_reloaded changed=%d", changed)

    def apply_event(self, event):
        """One engine input event: keys drive blueprints and the controller, mouse looks."""
        if self.paused or self.runtime is None or not isinstance(event, dict):
            return
        if not self.input.apply(event):
            return
        kind = event["kind"]
        if kind == "keyDown":
            code = str(event["code"])
            typing = self.input.text_active
            self.runtime.key_down(self.input.callback_payload())
            if typing or self.input.text_active:
                return
            if code in self._bindings["menu"]:
                self.set_ui_mode(True)
            elif code in self._bindings["interact"]:
                self._interact()
        elif kind == "keyUp":
            self.runtime.key_up(self.input.callback_payload())
        elif kind == "mouse" and event["event"] in ("down", "up"):
            payload = self.input.callback_payload()
            payload.update({name: self.mouse[name] for name in ("button", "x", "y")})
            if event["event"] == "down":
                self.runtime.mouse_down(payload)
            else:
                self.runtime.mouse_up(payload)

    # ---- interaction ---------------------------------------------------
    def _update_interaction(self):
        self.target = None
        if self.controller is None or self.ctx is None:
            return
        player = self.controller.state()
        radius = float(self.controller.config.get("interact_radius", 3.0))
        forward = self.controller.forward()
        best = None
        targets = self.controller.config.get("interactables")
        actors = (self.ctx.scene.actors if targets is None else
                  (self.ctx.actor(guid) for guid in targets))
        for actor in actors:
            if actor is None:
                continue
            guid = actor.guid
            if not guid or guid == self.controller.player:
                continue
            position = actor.position
            x, z = position.x, position.z
            dx, dz = x - player["x"], z - player["z"]
            distance = math.hypot(dx, dz)
            if distance > radius:
                continue
            if distance > 1e-6:
                dot = (dx * forward[0] + dz * forward[2]) / distance
                if dot < 0.2:
                    continue
            if best is None or distance < best[0]:
                best = (distance, {"guid": guid,
                                   "name": actor.name or guid})
        if best is not None:
            self.target = best[1]

    def _interact(self):
        if self.target is None or self.state != "playing" or self.paused:
            return
        logger.info("event=game.interact target=%s name=%s",
                    self.target["guid"], self.target["name"])
        self.runtime.interact({"target": self.target["guid"],
                               "name": self.target["name"]})

    # ---- animation/asset events ---------------------------------------
    def _poll_animation_events(self):
        """Dispatch the engine's asset-ready/animation-end events to blueprints."""
        if self.runtime is None or self.ctx is None:
            return
        wants_ready = self.runtime.has_handlers("asset_ready")
        wants_end = self.runtime.has_handlers("animation_end")
        if not wants_ready and not wants_end:
            return
        for event in self.ctx.scene.poll_actor_events():
            if event.kind == "asset_ready" and wants_ready:
                self.runtime.asset_ready({"target": event.target})
            elif event.kind == "animation_end" and wants_end:
                self.runtime.animation_end({"target": event.target, "clip": event.clip})

    # ---- triggers ------------------------------------------------------
    def _poll_trigger_events(self):
        """Dispatch engine trigger volume edges to blueprints."""
        if self.runtime is None or self.controller is None or not self.trigger_ids:
            return
        if not (self.runtime.has_handlers("trigger_enter") or
                self.runtime.has_handlers("trigger_exit")):
            return
        observer = self.ctx.actor(self.controller.player)
        if observer is None:
            return
        for event in self.ctx.scene.poll_triggers(observer.id):
            payload = {"target": event.target, "name": event.name}
            if event.entered:
                self.runtime.trigger_enter(payload)
            else:
                self.runtime.trigger_exit(payload)

    def _clear_triggers(self):
        for trigger_id in getattr(self, "trigger_ids", []):
            try:
                self.ctx.scene.destroy_trigger(trigger_id)
            except Exception:
                logger.exception("event=game.trigger_destroy_failed id=%s", trigger_id)
        self.trigger_ids = []

    # ---- game state ----------------------------------------------------
    def _set_hud(self, slot, text):
        self.hud[slot] = text

    def _broadcast(self, message):
        if self.runtime is None or self._broadcast_depth >= 8:
            return
        self._broadcast_depth += 1
        try:
            self.runtime.message({"message": message})
        finally:
            self._broadcast_depth -= 1

    def _set_game_state(self, state):
        if state not in ("won", "lost") or self.state != "playing":
            return {}
        self.state = state
        logger.info("event=game.state state=%s", state)
        self.set_ui_mode(True)
        return {}

    # ---- input ownership ----------------------------------------------
    def set_ui_mode(self, ui):
        """Hand input ownership to the Web page (menus, text fields) and pause the game."""
        self.ui_mode = bool(ui)
        self.paused = self.ui_mode
        self.input.cancel_pending()
        self.input.reset()
        try:
            self._set_input_mode(UI if self.ui_mode else self._gameplay_mode)
        except Exception:
            logger.exception("event=game.input_mode_failed ui=%s", self.ui_mode)
        logger.info("event=game.ui_mode ui=%s", self.ui_mode)
        return {}

    def menu(self, payload):
        if not isinstance(payload, dict):
            return self.set_ui_mode(True)
        return self.set_ui_mode(bool(payload.get("open", True)))

    # ---- save / load ---------------------------------------------------
    def _save_path(self):
        if not self.project_path:
            return None
        root = self._user_data_dir
        if root is None:
            root = game_paths.game_user_data_dir(self.project_path)
        return root / SAVE_FILE

    def _snapshot_variables(self):
        result = {}
        if self.runtime is None:
            return result
        for module in self.runtime.modules:
            values = {}
            for name, value in module.namespace.items():
                if _is_saveable(name, value):
                    values[name] = value
            if values:
                result[module.blueprint_id] = values
        return result

    def _restore_variables(self, data):
        if self.runtime is None or not isinstance(data, dict):
            return
        modules = {module.blueprint_id: module for module in self.runtime.modules}
        for blueprint_id, values in data.items():
            module = modules.get(blueprint_id)
            if module is None or not isinstance(values, dict):
                continue
            for name, value in values.items():
                if _is_saveable(name, value):
                    module.namespace[name] = value

    def save(self, payload=None):
        path = self._save_path()
        if path is None or self.runtime is None:
            return {"saved": False}
        data = {
            "format": SAVE_FORMAT,
            "scene": self.scene,
            "state": self.state,
            "player": self.controller.state() if self.controller is not None else None,
            "variables": self._snapshot_variables(),
        }
        try:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n",
                            encoding="utf-8")
        except OSError:
            logger.exception("event=game.save_failed project=%s", self.project_path)
            return {"saved": False}
        logger.info("event=game.saved path=%s", path)
        return {"saved": True, "path": str(path)}

    def load(self, payload=None):
        path = self._save_path()
        if path is None or self.runtime is None or not path.is_file():
            return {"loaded": False}
        try:
            data = json.loads(path.read_text(encoding="utf-8-sig"))
        except (OSError, ValueError):
            logger.exception("event=game.load_failed project=%s", self.project_path)
            return {"loaded": False}
        if not isinstance(data, dict) or data.get("format") != SAVE_FORMAT:
            return {"loaded": False}
        self._restore_variables(data.get("variables") or {})
        if self.controller is not None and data.get("player"):
            self.controller.restore(data["player"])
        self._last = None
        self.input.reset()
        saved_state = data.get("state")
        if saved_state in ("won", "lost"):
            self.state = saved_state
            self.set_ui_mode(True)
        else:
            self.state = "playing"
            self.set_ui_mode(False)
        logger.info("event=game.loaded path=%s state=%s", path, self.state)
        return {"loaded": True, "state": self.state}

    def restart(self, payload=None):
        """Reopen the project from disk: fresh scene, fresh blueprints, gameplay input."""
        logger.info("event=game.restart project=%s", self.project_path)
        self.stop()
        try:
            self._close_project()
        except Exception:
            logger.exception("event=game.restart_close_failed")
        self.scene = None
        self.modules = 0
        self.error = None
        self.started_at = None
        self._last = None
        self._attempts = 0
        self.ui_mode = False
        self.paused = False
        self.state = "playing"
        self.target = None
        self.hud.clear()
        self._broadcast_depth = 0
        self._clear_triggers()
        self.triggers = []
        self.input.reset()
        self._set_input_mode(self._gameplay_mode)
        self.start(self.project_path)
        return self.info()

    def quit(self, payload=None):
        if self.exiting:
            return {}
        logger.info("event=game.quit project=%s", self.project_path)
        # Engine shutdown invalidates weak scene handles. Release triggers first,
        # then keep the frame loop idle until the native stop flag arrives.
        self.exiting = True
        try:
            self.stop()
            self._request_exit()
        except Exception:
            self.exiting = False
            logger.exception("event=game.quit_failed")
            raise
        return {}
