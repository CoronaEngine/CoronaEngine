"""Built-in player controller: movement, mouse look, gravity/jump and a follow camera.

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
      "gravity": 18.0,
      "jump_speed": 5.0,
      "ground_y": 0.0,
      "player_radius": 0.3,
      "player_height": 1.2,
      "triggers": [{"actor": "<guid>", "radius": 0.6, "name": "Zone"}],
      "yaw": 0.0,
      "pitch": 0.0
    }

Horizontal collision uses the CPU AABB snapshots from ``ctx.bounds``; the character is a
vertical capsule approximated by a circle in XZ, and pushes out of solid actor boxes.
Trigger actors are excluded by GameRuntime so a trigger volume does not block movement.
"""
from __future__ import annotations

import json
import math
from pathlib import Path

import collision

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
    config["gravity"] = _number(data.get("gravity"), config["gravity"], minimum=0.0)
    config["jump_speed"] = _number(data.get("jump_speed"), config["jump_speed"], minimum=0.0)
    config["ground_y"] = _number(data.get("ground_y"), config["ground_y"])
    config["player_radius"] = _number(data.get("player_radius"),
                                      config["player_radius"], minimum=0.05)
    config["player_height"] = _number(data.get("player_height"),
                                      config["player_height"], minimum=0.1)
    config["actor_radius"] = _number(data.get("actor_radius"),
                                     config["actor_radius"], minimum=0.05)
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
    """One frame of gameplay: look, move with collision, vertical motion, then the camera."""

    def __init__(self, ctx, config):
        self._ctx = ctx
        self.config = config
        self.player = config["player"]
        self.yaw = float(config["yaw"])
        self.pitch = float(config["pitch"])
        self._position = tuple(float(v) for v in ctx.position(self.player))
        self._velocity_y = 0.0
        self._grounded = self._position[1] <= float(config.get("ground_y", 0.0)) + 1e-4
        self._jump_was_down = False
        self.ignore_actors = set()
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

        move = self._move_direction(keys)
        if move is not None and dt > 0.0:
            speed = float(self.config["move_speed"])
            if keys & RUN_KEYS:
                speed *= float(self.config["run_multiplier"])
            x, y, z = self._position
            target_x = x + move[0] * speed * dt
            target_z = z + move[2] * speed * dt
            target_x, target_z = self._resolve_horizontal(target_x, target_z)
            self._position = (target_x, y, target_z)

        self._step_vertical(dt, keys)
        self._ctx.set_position(self.player, *self._position)
        self._place_camera()

    def _resolve_horizontal(self, x, z):
        """Push the XZ circle out of solid actors; triggers are ignored.

        Skinned actors publish a zero/flat AABB until the geometry is ready, so the
        controller treats every solid actor as a vertical circle around its transform.
        AABB-based blocking can be layered on later once the published bounds are reliable.
        """
        radius = float(self.config.get("player_radius", 0.3))
        actor_radius = float(self.config.get("actor_radius", 0.5))
        height = float(self.config.get("player_height", 1.2))
        minimum = radius + actor_radius
        for _ in range(2):
            changed = False
            for actor in self._ctx.actors():
                if not isinstance(actor, dict):
                    continue
                guid = str(actor.get("guid") or "")
                if not guid or guid == self.player or guid in self.ignore_actors:
                    continue
                target = self._ctx.position(guid)
                feet = self._position[1]
                if not (target[1] - 0.5 <= feet <= target[1] + 2.0):
                    continue
                dx = x - target[0]
                dz = z - target[2]
                distance = math.hypot(dx, dz)
                if distance >= minimum:
                    continue
                if distance <= 1e-6:
                    x = target[0] + minimum
                    z = target[2]
                else:
                    x = target[0] + dx / distance * minimum
                    z = target[2] + dz / distance * minimum
                changed = True
            if not changed:
                break
        return x, z

    def _step_vertical(self, dt, keys):
        gravity = float(self.config.get("gravity", 18.0))
        ground = float(self.config.get("ground_y", 0.0))
        jump_down = JUMP_KEY in keys
        if jump_down and not self._jump_was_down and self._grounded:
            self._velocity_y = float(self.config.get("jump_speed", 5.0))
            self._grounded = False
        self._jump_was_down = jump_down

        x, y, z = self._position
        if not self._grounded:
            self._velocity_y -= gravity * dt
        y += self._velocity_y * dt
        if y <= ground:
            y = ground
            self._velocity_y = 0.0
            self._grounded = True
        else:
            self._grounded = False
        self._position = (x, y, z)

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
        self._velocity_y = 0.0
        self._grounded = y <= float(self.config.get("ground_y", 0.0)) + 1e-4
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
