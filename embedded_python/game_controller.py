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

FORWARD_KEYS = {"KeyW"}
BACK_KEYS = {"KeyS"}
LEFT_KEYS = {"KeyA"}
RIGHT_KEYS = {"KeyD"}
RUN_KEYS = {"ShiftLeft", "ShiftRight"}
JUMP_KEY = "Space"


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
    player = data.get("player")
    if not isinstance(player, str) or not player.strip():
        raise ValueError("game.json needs a non-empty 'player' guid")

    config = dict(DEFAULT_CONFIG)
    config["player"] = player.strip()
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
        self.player = config["player"]
        self.yaw = float(config["yaw"])
        self.pitch = float(config["pitch"])
        self._position = tuple(float(v) for v in ctx.position(self.player))
        self._grounded = True
        self._jump_was_down = False
        self._skip_state_position = False
        self.camera_id = self._resolve_camera()

    def _resolve_camera(self):
        cameras = self._ctx.cameras() or []
        index = int(self.config["camera"])
        if 0 <= index < len(cameras):
            return cameras[index].get("id")
        if cameras:
            return cameras[0].get("id")
        return None

    def update(self, dt, keys, look_dx=0.0, look_dy=0.0):
        dt = max(0.0, float(dt))
        sensitivity = float(self.config["look_sensitivity"])
        self.yaw += float(look_dx) * sensitivity
        self.pitch = _clamp_pitch(self.pitch - float(look_dy) * sensitivity,
                                  self.config["pitch_limit"])

        state = self._ctx.move_state(self.player) or {}
        if isinstance(state, dict) and state.get("valid"):
            position = state.get("position")
            if (not self._skip_state_position and isinstance(position, (list, tuple))
                    and len(position) == 3):
                self._position = tuple(float(v) for v in position)
            self._grounded = bool(state.get("grounded", self._grounded))
            self._skip_state_position = False
        in_flight = bool(state.get("in_flight")) if isinstance(state, dict) else False

        if dt > 0.0 and not in_flight:
            direction = self._move_direction(keys)
            speed = float(self.config["move_speed"])
            if keys & RUN_KEYS:
                speed *= float(self.config["run_multiplier"])
            vx = direction[0] * speed if direction is not None else 0.0
            vz = direction[2] * speed if direction is not None else 0.0
            jump_down = JUMP_KEY in keys
            jump = jump_down and not self._jump_was_down and self._grounded
            self._ctx.move(self.player, (vx, 0.0, vz), dt, jump)
            self._jump_was_down = jump_down

        self._place_camera()

    def _move_direction(self, keys):
        forward = 0.0
        if keys & FORWARD_KEYS:
            forward += 1.0
        if keys & BACK_KEYS:
            forward -= 1.0
        strafe = 0.0
        if keys & RIGHT_KEYS:
            strafe += 1.0
        if keys & LEFT_KEYS:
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
        self._ctx.set_camera_pose(self.camera_id, position, forward,
                                  (0.0, 1.0, 0.0), float(self.config["camera_fov"]))

    def state(self):
        x, y, z = self._position
        return {"x": x, "y": y, "z": z, "yaw": self.yaw, "pitch": self.pitch,
                "grounded": self._grounded}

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
        self._skip_state_position = True
        self.yaw = yaw
        self.pitch = _clamp_pitch(pitch, self.config["pitch_limit"])
        self._ctx.set_position(self.player, x, y, z)
        self._place_camera()

    def forward(self):
        cos_pitch = math.cos(self.pitch)
        return (math.sin(self.yaw) * cos_pitch,
                math.sin(self.pitch),
                math.cos(self.yaw) * cos_pitch)


def _clamp_pitch(pitch, limits):
    low, high = limits
    return max(float(low), min(float(high), pitch))
