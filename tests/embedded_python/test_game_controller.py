"""Player controller: engine-driven movement, mouse look and third-person camera.

The controller only submits velocity/jump to the engine's ``Actor::move`` and follows the
returned ``MoveState``; gravity, jumping and collision belong to Mechanics.
"""
import math
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import game_controller  # noqa: E402


from blueprint_fakes import ReflectedContext


class FakeContext(ReflectedContext):
    def __init__(self, position=(0.0, 0.0, 0.0), cameras=None):
        self.position_value = list(position)
        self.cameras_value = cameras if cameras is not None else [{"id": 7, "active": True}]
        self.moved = []
        self.poses = []
        self.move_calls = []
        self.move_state_value = {
            "valid": False, "in_flight": False, "grounded": False,
            "position": list(position),
        }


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


def test_walks_forward_through_the_engine():
    ctx, controller = make()
    controller.update(0.5, {"KeyW"}, 0.0, 0.0)
    controller.update(0.5, {"KeyW"}, 0.0, 0.0)

    assert ctx.move_calls[-1]["velocity"] == (0.0, 0.0, pytest.approx(2.0))
    assert controller.state()["z"] == pytest.approx(1.0)


def test_back_and_strafe_use_the_camera_basis():
    ctx, controller = make()
    controller.update(0.5, {"KeyS"}, 0.0, 0.0)
    controller.update(0.5, {"KeyD"}, 0.0, 0.0)

    assert ctx.move_calls[0]["velocity"] == (0.0, 0.0, pytest.approx(-2.0))
    assert ctx.move_calls[1]["velocity"] == (pytest.approx(2.0), 0.0, 0.0)


def test_shift_runs():
    ctx, controller = make()
    controller.update(0.5, {"KeyW", "ShiftLeft"}, 0.0, 0.0)

    assert ctx.move_calls[-1]["velocity"][2] == pytest.approx(4.0)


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


def test_jump_is_edge_triggered_and_only_when_grounded():
    ctx, controller = make()
    controller.update(1.0 / 60.0, {"Space"})
    assert ctx.move_calls[-1]["jump"] is True

    controller.update(1.0 / 60.0, {"Space"})
    assert ctx.move_calls[-1]["jump"] is False

    controller.update(1.0 / 60.0, set())
    controller.update(1.0 / 60.0, {"Space"})
    assert ctx.move_calls[-1]["jump"] is True


def test_in_flight_moves_are_not_resubmitted():
    ctx, controller = make()
    ctx.move_state_value = {
        "valid": True, "in_flight": True, "grounded": True,
        "position": [1.0, 0.0, 0.0],
    }
    controller.update(1.0 / 60.0, {"KeyW"})

    assert ctx.move_calls == []
    assert controller.state()["x"] == pytest.approx(1.0)


def test_restore_sets_the_player_without_snapping_back():
    ctx, controller = make()
    controller.restore({"x": 3.0, "y": 0.0, "z": 4.0, "yaw": 0.5, "pitch": 0.2})

    assert ctx.moved[-1] == (3.0, 0.0, 4.0)
    controller.update(1.0 / 60.0, set())
    assert controller.state()["x"] == pytest.approx(3.0)
    assert controller.state()["z"] == pytest.approx(4.0)


def test_restore_ignores_stale_motion_until_new_move_completes():
    ctx, controller = make()
    controller.restore(dict(x=3, y=0, z=4, yaw=0, pitch=0))
    for busy in (True, True, False, True):
        ctx.move_state_value = dict(valid=True, in_flight=busy, grounded=True,
                                    position=[0, 0, 0])
        controller.update(1 / 60, set())
        assert controller.state()["x"] == 3
    ctx.move_state_value.update(in_flight=False, position=[3.1, 0, 4])
    controller.update(1 / 60, set())
    assert controller.state()["x"] == 3.1


def test_facing_follows_completed_rotation_and_preserves_movement_on_restore():
    from blueprint_fakes import Vec3
    ctx, controller = make(config={"model_front_yaw": math.pi})
    controller.face(math.pi / 2)
    ctx.move_state_value.update(valid=True, rotation=Vec3(0, -math.pi / 2, 0))
    controller.update(0.02, {"KeyW"})
    assert controller.forward() == pytest.approx((1, 0, 0))
    assert ctx.move_calls[-1]["velocity"] == pytest.approx((0, 0, 2))
    saved = controller.state()
    assert saved["facing_yaw"] == pytest.approx(math.pi / 2)
    controller.face(0)
    controller.restore(saved)
    submitted = []
    player = ctx.actor(controller.player)
    player.move = submitted.append
    ctx.actor = lambda guid: player
    controller.update(0.02, set())
    assert submitted[-1].turn and submitted[-1].facing == pytest.approx(-math.pi / 2)
