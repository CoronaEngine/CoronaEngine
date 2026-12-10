"""Player controller: held-key movement, mouse look and third-person camera.

The controller is pure Python over the bridge context; it is built from the project's
optional ``game.json`` and driven once per frame by GameRuntime.
"""
import math
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import game_controller  # noqa: E402


class FakeContext:
    def __init__(self, position=(0.0, 0.0, 0.0), cameras=None):
        self.position_value = list(position)
        self.cameras_value = cameras if cameras is not None else [{"id": 7, "active": True}]
        self.moved = []
        self.poses = []
        self.actors_value = []
        self.bounds_value = {}
        self.actor_positions = {}

    def position(self, guid):
        return tuple(self.actor_positions.get(guid, self.position_value))

    def set_position(self, guid, x, y, z):
        self.position_value = [x, y, z]
        self.moved.append((x, y, z))

    def cameras(self):
        return self.cameras_value

    def actors(self):
        return self.actors_value

    def bounds(self, guid):
        return self.bounds_value.get(guid)

    def set_camera_pose(self, camera, position, forward, world_up=(0.0, 1.0, 0.0), fov=45.0):
        self.poses.append({"camera": camera, "position": list(position),
                           "forward": list(forward), "world_up": list(world_up), "fov": fov})


CONFIG = {
    "player": "g-1",
    "camera": 0,
    "move_speed": 2.0,
    "run_multiplier": 2.0,
    "look_sensitivity": 0.01,
    "pitch_limit": (-1.2, 1.2),
    "camera_distance": 4.0,
    "camera_height": 1.5,
    "camera_fov": 45.0,
    "yaw": 0.0,
    "pitch": 0.0,
}


def make(config=None, **kwargs):
    ctx = kwargs.pop("ctx", None) or FakeContext()
    return ctx, game_controller.PlayerController(ctx, {**CONFIG, **(config or {})})


def test_walks_along_yaw_when_w_is_held():
    ctx, controller = make()
    controller.update(0.5, {"KeyW"}, 0.0, 0.0)

    assert ctx.moved == [(0.0, 0.0, pytest.approx(1.0))]


def test_back_and_strafe_follow_the_camera_basis():
    ctx, controller = make()
    controller.update(0.5, {"KeyS"}, 0.0, 0.0)
    controller.update(0.5, {"KeyD"}, 0.0, 0.0)

    assert ctx.moved[0] == (0.0, 0.0, pytest.approx(-1.0))
    assert ctx.moved[1] == (pytest.approx(1.0), 0.0, pytest.approx(-1.0))


def test_shift_runs():
    ctx, controller = make()
    controller.update(0.5, {"KeyW", "ShiftLeft"}, 0.0, 0.0)

    assert ctx.moved == [(0.0, 0.0, pytest.approx(2.0))]


def test_mouse_dx_turns_and_the_camera_orbits_behind_the_player():
    ctx, controller = make()
    controller.update(0.1, set(), 100.0, 0.0)

    assert controller.yaw == pytest.approx(1.0)
    pose = ctx.poses[-1]
    forward = (math.sin(1.0), 0.0, math.cos(1.0))
    assert pose["forward"] == pytest.approx(list(forward))
    assert pose["position"][0] == pytest.approx(-4.0 * math.sin(1.0))
    assert pose["position"][2] == pytest.approx(-4.0 * math.cos(1.0))
    assert pose["position"][1] == pytest.approx(1.5)


def test_mouse_dy_pitches_and_is_clamped():
    ctx, controller = make()
    controller.update(0.1, set(), 0.0, -1000.0)

    assert controller.pitch == pytest.approx(1.2)
    controller.update(0.1, set(), 0.0, 100000.0)
    assert controller.pitch == pytest.approx(-1.2)


def test_uses_the_configured_camera_index():
    camera_two = [{"id": 3}, {"id": 9}]
    ctx, controller = make(config={"camera": 1}, ctx=FakeContext(cameras=camera_two))
    controller.update(0.1, set(), 0.0, 0.0)

    assert ctx.poses[-1]["camera"] == 9


def test_state_reports_position_and_view():
    ctx, controller = make()
    controller.update(0.5, {"KeyW"}, 50.0, -20.0)

    state = controller.state()
    assert state["x"] == pytest.approx(math.sin(0.5))
    assert state["z"] == pytest.approx(math.cos(0.5))
    assert state["yaw"] == pytest.approx(0.5)
    assert state["pitch"] == pytest.approx(0.2)


def test_missing_config_disables_the_controller(tmp_path):
    assert game_controller.load_game_config(tmp_path) is None


def test_config_is_validated(tmp_path):
    (tmp_path / "game.json").write_text('{"player": "", "move_speed": 3}', encoding="utf-8")
    with pytest.raises(ValueError):
        game_controller.load_game_config(tmp_path)


def test_config_defaults_are_filled(tmp_path):
    (tmp_path / "game.json").write_text('{"player": "g-1"}', encoding="utf-8")
    config = game_controller.load_game_config(tmp_path)

    assert config["player"] == "g-1"
    assert config["camera"] == 0
    assert config["move_speed"] > 0
    assert config["camera_distance"] > 0


def test_triggers_are_validated(tmp_path):
    (tmp_path / "game.json").write_text(
        '{"player": "g-1", "triggers": [{"actor": "g-2", "radius": 1.5}]}',
        encoding="utf-8")
    config = game_controller.load_game_config(tmp_path)
    assert config["triggers"] == [{"actor": "g-2", "radius": 1.5, "name": "g-2"}]

    (tmp_path / "game.json").write_text('{"player": "g-1", "triggers": [{}]}', encoding="utf-8")
    with pytest.raises(ValueError):
        game_controller.load_game_config(tmp_path)


def test_gravity_lands_on_the_ground():
    ctx = FakeContext(position=(0.0, 2.0, 0.0))
    controller = game_controller.PlayerController(ctx, {**CONFIG, "gravity": 18.0})
    for _ in range(120):
        controller.update(1.0 / 60.0, set())
    assert controller.state()["y"] == pytest.approx(0.0)
    assert controller.state()["grounded"] is True


def test_space_jumps_and_lands():
    ctx, controller = make()
    controller.update(1.0 / 60.0, {"Space"})
    assert controller.state()["y"] > 0.0
    for _ in range(180):
        controller.update(1.0 / 60.0, set())
    assert controller.state()["y"] == pytest.approx(0.0)
    assert controller.state()["grounded"] is True


def test_walls_block_horizontal_movement():
    ctx, controller = make()
    ctx.actors_value = [{"guid": "wall"}]
    ctx.actor_positions["wall"] = (0.0, 0.0, 1.0)
    for _ in range(90):
        controller.update(1.0 / 60.0, {"KeyW"})
    assert controller.state()["z"] <= 0.21
    assert controller.state()["z"] > 0.1


def test_ignored_actors_do_not_block():
    ctx, controller = make()
    ctx.actors_value = [{"guid": "wall"}]
    ctx.actor_positions["wall"] = (0.0, 0.0, 1.0)
    controller.ignore_actors = {"wall"}
    for _ in range(90):
        controller.update(1.0 / 60.0, {"KeyW"})
    assert controller.state()["z"] > 2.0
