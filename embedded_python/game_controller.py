"""Built-in player controller: movement through the engine's swept move, mouse look and a follow camera.

Opt-in through ``<project>/game.json``:

    {
      "player": "<actor guid>",
      "camera": 0,
      "move_speed": 3.0,
      "run_multiplier": 1.8,
      "look_sensitivity": 0.0025,
      "pitch_limit": [-1.2, 1.2],
      "camera_distance": 4.0,
      "camera_height": 1.5,
      "camera_fov": 45.0,
      "interact_radius": 3.0,
      "yaw": 0.0,
      "pitch": 0.0
    }

Horizontal movement, gravity, jumping and collision are resolved by the engine
(``Actor::move`` / Mechanics swept mesh against scene geometry and the scene floor).
The controller only supplies a per-frame velocity and jump edge, and reads the resulting
``MoveState``. It never writes the actor transform itself, so the engine owns physics.
"""
from __future__ import annotations

import json
import math
from pathlib import Path

DEFAULT_CONFIG = {
    "camera": 0,
    "move_speed": 3.0,
    "run_multiplier": 1.8,
    "look_sensitivity": 0.0025,
    "pitch_limit": (-1.2, 1.2),
    "camera_distance": 4.0,
    "camera_height": 1.5,
    "camera_fov": 45.0,
    "interact_radius": 3.0,
    # Legacy physics keys stay accepted so old game.json files keep opening; the
    # engine now owns gravity, jumping and collision.
    "gravity": 18.0,
    "jump_speed": 5.0,
    "ground_y": 0.0,
    "player_radius": 0.3,
    "player_height": 1.2,
    "actor_radius": 0.5,
    "yaw": 0.0,
    "pitch": 0.0,
}

# These defaults belong only to the optional sample controller.
DEFAULT_BINDINGS = {
    "forward": ("KeyW",), "back": ("KeyS",), "left": ("KeyA",), "right": ("KeyD",),
    "run": ("ShiftLeft", "ShiftRight"), "jump": ("Space",),
    "menu": ("Escape",), "interact": ("KeyE",),
}


def input_options(data):
    options = data.get("input", {})
    if not isinstance(options, dict) or not isinstance(options.get("defaults", True), bool):
        raise ValueError("game.json input.defaults must be a boolean")
    enabled = options.get("defaults", True)
    mode = options.get("mouse_mode", "relative" if enabled else "absolute")
    if mode not in ("absolute", "relative"):
        raise ValueError("game.json input.mouse_mode must be absolute or relative")
    overrides = options.get("bindings", {})
    if not isinstance(overrides, dict):
        raise ValueError("game.json input.bindings must be an object")
    bindings = {}
    for action, default in DEFAULT_BINDINGS.items():
        codes = overrides.get(action, default)
        if not isinstance(codes, (list, tuple)) or not all(isinstance(c, str) and c for c in codes):
            raise ValueError(f"input.bindings.{action} must be a list of key codes")
        bindings[action] = tuple(codes) if enabled else ()
    return {"defaults": enabled, "mouse_mode": mode, "bindings": bindings}


def _number(value, fallback, *, minimum=None, maximum=None):
    try:
        number = float(value)
    except (TypeError, ValueError):
        return fallback
    if not math.isfinite(number):
        return fallback
    if minimum is not None and number < minimum:
        number = minimum
    if maximum is not None and number > maximum:
        number = maximum
    return number


def load_game_config(project_path):
    """Read the optional ``game.json``; ``None`` means the controller is disabled."""
    path = Path(project_path) / "game.json"
    if not path.is_file():
        return None
    try:
        data = json.loads(path.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError) as error:
        raise ValueError(f"game.json is not valid JSON: {error}") from error
    if not isinstance(data, dict):
        raise ValueError("game.json must be an object")
    options = input_options(data)
    if not options["defaults"] or ("input" in data and "player" not in data):
        return {"input": options}
    player = data.get("player")
    if not isinstance(player, str) or not player.strip():
        raise ValueError("game.json needs a non-empty 'player' guid")

    config = dict(DEFAULT_CONFIG)
    config["input"] = options
    config["player"] = player.strip()
    config["face_camera"] = data.get("face_camera") is True
    config["model_front_yaw"] = _number(data.get("model_front_yaw"), 0.0)
    config["camera"] = int(_number(data.get("camera"), config["camera"], minimum=0))
    config["move_speed"] = _number(data.get("move_speed"), config["move_speed"], minimum=0.1)
    config["run_multiplier"] = _number(data.get("run_multiplier"), config["run_multiplier"],
                                       minimum=1.0)
    config["look_sensitivity"] = _number(data.get("look_sensitivity"),
                                         config["look_sensitivity"], minimum=0.0001)
    config["camera_distance"] = _number(data.get("camera_distance"),
                                        config["camera_distance"], minimum=0.5)
    config["camera_height"] = _number(data.get("camera_height"), config["camera_height"],
                                      minimum=0.0)
    config["camera_fov"] = _number(data.get("camera_fov"), config["camera_fov"],
                                   minimum=1.0, maximum=179.0)
    config["interact_radius"] = _number(data.get("interact_radius"),
                                        config["interact_radius"], minimum=0.5)
    for key in ("gravity", "jump_speed", "ground_y", "player_radius", "player_height",
                "actor_radius"):
        if key in data:
            config[key] = _number(data.get(key), config[key])
    config["yaw"] = _number(data.get("yaw"), config["yaw"])
    config["pitch"] = _number(data.get("pitch"), config["pitch"])

    if "interactables" in data:
        targets = data["interactables"]
        if not isinstance(targets, list) or not all(
                isinstance(guid, str) and guid.strip() for guid in targets):
            raise ValueError("game.json 'interactables' must be an array of actor guids")
        config["interactables"] = [guid.strip() for guid in targets]

    triggers = data.get("triggers")
    config["triggers"] = []
    if triggers is not None:
        if not isinstance(triggers, list):
            raise ValueError("game.json 'triggers' must be an array")
        for item in triggers:
            if not isinstance(item, dict):
                raise ValueError("each trigger must be an object")
            actor = str(item.get("actor") or "").strip()
            if not actor:
                raise ValueError("each trigger needs a non-empty 'actor' guid")
            config["triggers"].append({
                "actor": actor,
                "radius": _number(item.get("radius"), 0.0, minimum=0.0),
                "name": str(item.get("name") or actor),
            })

    limit = data.get("pitch_limit")
    if isinstance(limit, (list, tuple)) and len(limit) == 2:
        low = _number(limit[0], -1.2, minimum=-1.5, maximum=1.5)
        high = _number(limit[1], 1.2, minimum=-1.5, maximum=1.5)
        if low > high:
            low, high = high, low
        config["pitch_limit"] = (low, high)
    return config


class PlayerController:
    """One frame of gameplay: look, submit velocity to the engine, then follow the result."""

    def __init__(self, ctx, config):
        self._ctx = ctx
        self.config = config
        bindings = config.get("input", {}).get("bindings", DEFAULT_BINDINGS)
        self._keys = {action: frozenset(codes) for action, codes in bindings.items()}
        self.player = config["player"]
        self.yaw = float(config["yaw"])
        self.pitch = float(config["pitch"])
        self._front_offset = config.get("model_front_yaw", 0.0)
        self._face_camera = config.get("face_camera", False)
        self._target_yaw = self.yaw if self._face_camera else None
        self.facing_yaw = self.yaw
        actor = ctx.actor(self.player)
        if actor is None:
            raise ValueError(f"Unknown player: {self.player}")
        position = actor.position
        self._position = (position.x, position.y, position.z)
        self._grounded = True
        self._jump_was_down = False
        self._restore_phase = None
        self._camera = self._resolve_camera()
        self.camera_id = self._camera.id if self._camera is not None else None

    def _resolve_camera(self):
        cameras = self._ctx.scene.cameras
        index = int(self.config["camera"])
        if 0 <= index < len(cameras):
            return cameras[index]
        if cameras:
            return cameras[0]
        return None

    def face(self, yaw):
        """Request a world-space heading in radians on the next available move."""
        if not math.isfinite(yaw):
            raise ValueError("heading must be finite")
        self._target_yaw = yaw

    def update(self, dt, keys, look_dx=0.0, look_dy=0.0):
        dt = max(0.0, float(dt))
        sensitivity = float(self.config["look_sensitivity"])
        self.yaw += float(look_dx) * sensitivity
        self.pitch = _clamp_pitch(self.pitch - float(look_dy) * sensitivity,
                                  self.config["pitch_limit"])
        if self._face_camera:
            # Submit the new camera heading with this move, even when standing still.
            self._target_yaw = self.yaw

        actor = self._ctx.actor(self.player)
        if actor is None:
            return
        state = actor.move_state
        if self._restore_phase == "submitted" and not state.in_flight:
            self._restore_phase = None
        if state.valid and self._restore_phase is None:
            position = state.position
            self._position = (position.x, position.y, position.z)
            self._grounded = state.grounded
            if self._target_yaw is not None:
                self.facing_yaw = math.remainder(state.rotation.y + self._front_offset, math.tau)

        if dt > 0.0 and not state.in_flight:
            direction = self._move_direction(keys)
            speed = float(self.config["move_speed"])
            if keys & self._keys["run"]:
                speed *= float(self.config["run_multiplier"])
            vx = direction[0] * speed if direction is not None else 0.0
            vz = direction[2] * speed if direction is not None else 0.0
            jump_down = bool(keys & self._keys["jump"])
            jump = jump_down and not self._jump_was_down and self._grounded
            motion = self._ctx.sdk.move_input()
            motion.velocity = self._ctx.sdk.vec3(vx, 0.0, vz)
            motion.dt = dt
            motion.jump = jump
            if self._target_yaw is not None:
                motion.turn = True
                motion.facing = math.remainder(self._target_yaw - self._front_offset, math.tau)
            actor.move(motion)
            # A pre-load move may stay in flight for many frames. Only a new
            # submission at the restored pose can replace the old result.
            if self._restore_phase == "pending":
                self._restore_phase = "submitted"
            self._jump_was_down = jump_down

        self._place_camera()

    def _move_direction(self, keys):
        forward = 0.0
        if keys & self._keys["forward"]:
            forward += 1.0
        if keys & self._keys["back"]:
            forward -= 1.0
        strafe = 0.0
        if keys & self._keys["right"]:
            strafe += 1.0
        if keys & self._keys["left"]:
            strafe -= 1.0
        if forward == 0.0 and strafe == 0.0:
            return None
        basis_forward = (math.sin(self.yaw), 0.0, math.cos(self.yaw))
        basis_right = (math.cos(self.yaw), 0.0, -math.sin(self.yaw))
        x = basis_forward[0] * forward + basis_right[0] * strafe
        z = basis_forward[2] * forward + basis_right[2] * strafe
        length = math.hypot(x, z)
        if length <= 0.0:
            return None
        return (x / length, 0.0, z / length)

    def _place_camera(self):
        if self.camera_id is None:
            return
        x, y, z = self._position
        center = (x, y + float(self.config["camera_height"]), z)
        cos_pitch = math.cos(self.pitch)
        forward = (math.sin(self.yaw) * cos_pitch,
                   math.sin(self.pitch),
                   math.cos(self.yaw) * cos_pitch)
        distance = float(self.config["camera_distance"])
        position = (center[0] - forward[0] * distance,
                    center[1] - forward[1] * distance,
                    center[2] - forward[2] * distance)
        try:
            pose = self._camera.pose
            pose.position = self._ctx.sdk.vec3(*position)
            pose.forward = self._ctx.sdk.vec3(*forward)
            pose.world_up = self._ctx.sdk.vec3(0.0, 1.0, 0.0)
            pose.fov = float(self.config["camera_fov"])
            self._camera.pose = pose
        except ReferenceError:
            self._camera = self._resolve_camera()
            self.camera_id = self._camera.id if self._camera is not None else None

    def state(self):
        x, y, z = self._position
        result = {"x": x, "y": y, "z": z, "yaw": self.yaw, "pitch": self.pitch,
                  "grounded": self._grounded}
        if self._target_yaw is not None:
            result["facing_yaw"] = self.facing_yaw
        return result

    def restore(self, state):
        """Put the player and camera back where a save left them."""
        if not isinstance(state, dict):
            return
        try:
            x = float(state["x"])
            y = float(state["y"])
            z = float(state["z"])
            yaw = float(state["yaw"])
            pitch = float(state["pitch"])
        except (KeyError, TypeError, ValueError):
            return
        self._position = (x, y, z)
        self._grounded = False
        self._restore_phase = "pending"
        self.yaw = yaw
        if self._face_camera:
            self._target_yaw = yaw
        elif self._target_yaw is not None or "facing_yaw" in state:
            self.face(_number(state.get("facing_yaw"), yaw))
        self.pitch = _clamp_pitch(pitch, self.config["pitch_limit"])
        actor = self._ctx.actor(self.player)
        if actor is not None:
            actor.position = self._ctx.sdk.vec3(x, y, z)
        self._place_camera()

    def forward(self):
        if self._target_yaw is not None:
            return (math.sin(self.facing_yaw), 0.0, math.cos(self.facing_yaw))
        cos_pitch = math.cos(self.pitch)
        return (math.sin(self.yaw) * cos_pitch,
                math.sin(self.pitch),
                math.cos(self.yaw) * cos_pitch)


def _clamp_pitch(pitch, limits):
    low, high = limits
    return max(float(low), min(float(high), pitch))
