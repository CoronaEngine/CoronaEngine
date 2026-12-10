"""The executor that runs generated blueprint modules.

The runtime is the other half of the generator: it loads ``blueprints/*.py``, dispatches the
four handler kinds, drives generators one frame at a time, isolates failures and maps them
back to nodes through ``__line_map__``. ``BridgeContext`` is the only ``ctx`` surface and it
speaks the existing bridge calls.
"""
import logging
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import blueprint_codegen  # noqa: E402
import blueprint_runtime  # noqa: E402


class FakeContext:
    def __init__(self):
        self.logs = []
        self.fail_on = None

    def log(self, text):
        if self.fail_on and self.fail_on in text:
            raise RuntimeError("boom")
        self.logs.append(text)

    def wait(self, seconds):
        yield float(seconds)


def node(node_type, node_id, fields=None):
    return {"id": node_id, "type": node_type, "position": {"x": 0, "y": 0},
            "fields": dict(fields or {})}


def edge(edge_id, source, source_port, target, target_port):
    return {"id": edge_id, "source": source, "sourcePort": source_port,
            "target": target, "targetPort": target_port}


def write_module(directory, nodes, edges=None, variables=(), blueprint_id="bp-test-000001"):
    compiled = blueprint_codegen.compile_graph(
        {"version": 1, "nodes": nodes, "edges": list(edges or [])}, list(variables),
        blueprint_id=blueprint_id, blueprint_name="测试")
    assert compiled["ok"] is True, compiled["diagnostics"]
    path = Path(directory) / f"{blueprint_id}.py"
    path.write_text(compiled["source"], encoding="utf-8")
    return path


def test_dispatches_start_tick_and_key_events(tmp_path):
    write_module(
        tmp_path,
        [
            node("on_start", "n1"), node("log", "n2", {"TEXT": "started"}),
            node("on_tick", "n3"), node("log", "n4", {"TEXT": "tick"}),
            node("on_key_down", "n5", {"KEY": "KeyE"}), node("log", "n6", {"TEXT": "pressed"}),
        ],
        [
            edge("e1", "n1", "then", "n2", "exec"),
            edge("e2", "n3", "then", "n4", "exec"),
            edge("e3", "n5", "then", "n6", "exec"),
        ],
    )
    ctx = FakeContext()
    runtime = blueprint_runtime.BlueprintRuntime(ctx)
    assert runtime.load(tmp_path) == 1

    runtime.start()
    runtime.tick(1.0 / 60.0)
    runtime.key_down({"code": "KeyE"})
    runtime.key_up({"code": "KeyE"})

    assert ctx.logs == ["started", "tick", "pressed"]


def test_wait_resumes_after_the_requested_time(tmp_path):
    write_module(
        tmp_path,
        [
            node("on_start", "n1"), node("log", "n2", {"TEXT": "a"}),
            node("wait", "n3", {"SECONDS": 0.1}), node("log", "n4", {"TEXT": "b"}),
        ],
        [
            edge("e1", "n1", "then", "n2", "exec"),
            edge("e2", "n2", "then", "n3", "exec"),
            edge("e3", "n3", "then", "n4", "exec"),
        ],
    )
    ctx = FakeContext()
    runtime = blueprint_runtime.BlueprintRuntime(ctx)
    runtime.load(tmp_path)

    runtime.start()
    assert ctx.logs == ["a"]
    runtime.tick(0.05)
    assert ctx.logs == ["a"]
    runtime.tick(0.06)
    assert ctx.logs == ["a", "b"]


def test_a_failing_handler_is_isolated_and_reports_its_node(tmp_path, caplog):
    write_module(
        tmp_path,
        [
            node("on_key_down", "n1", {"KEY": "KeyE"}), node("log", "n2", {"TEXT": "boom"}),
            node("on_key_down", "n3", {"KEY": "KeyE"}), node("log", "n4", {"TEXT": "second"}),
        ],
        [
            edge("e1", "n1", "then", "n2", "exec"),
            edge("e2", "n3", "then", "n4", "exec"),
        ],
    )
    ctx = FakeContext()
    ctx.fail_on = "boom"
    runtime = blueprint_runtime.BlueprintRuntime(ctx)
    runtime.load(tmp_path)

    with caplog.at_level(logging.ERROR, logger="blueprint"):
        runtime.key_down({"code": "KeyE"})

    assert ctx.logs == ["second"]
    assert "event=blueprint.error" in caplog.text
    assert "node=n2" in caplog.text


def test_a_waiting_tick_handler_is_not_reentered(tmp_path):
    write_module(
        tmp_path,
        [
            node("on_tick", "n1"), node("log", "n2", {"TEXT": "t"}),
            node("wait", "n3", {"SECONDS": 0.2}), node("log", "n4", {"TEXT": "done"}),
        ],
        [
            edge("e1", "n1", "then", "n2", "exec"),
            edge("e2", "n2", "then", "n3", "exec"),
            edge("e3", "n3", "then", "n4", "exec"),
        ],
    )
    ctx = FakeContext()
    runtime = blueprint_runtime.BlueprintRuntime(ctx)
    runtime.load(tmp_path)

    runtime.tick(0.0)
    assert ctx.logs == ["t"]
    runtime.tick(0.1)
    assert ctx.logs == ["t"]
    runtime.tick(0.1)
    assert ctx.logs == ["t", "done", "t"]


def test_load_skips_a_module_without_handlers(tmp_path):
    write_module(tmp_path, [node("on_start", "n1")], blueprint_id="bp-test-000001")
    (tmp_path / "bp-test-000002.py").write_text("x = 1\n", encoding="utf-8")
    (tmp_path / "broken.py").write_text("def broken(:\n", encoding="utf-8")

    runtime = blueprint_runtime.BlueprintRuntime(FakeContext())
    assert runtime.load(tmp_path) == 1
    assert runtime.module_ids() == ["bp-test-000001"]
    assert blueprint_runtime.BlueprintRuntime(FakeContext()).load(tmp_path / "missing") == 0


class FakeBridge:
    def __init__(self):
        self.calls = []
        self.actors = [{"id": 3, "guid": "g-1"}]
        self.transforms = {3: {"position": [1.0, 2.0, 3.0],
                               "rotation": {"pitch": 0.0, "yaw": 0.0, "roll": 0.0},
                               "scale": [1.0, 1.0, 1.0]}}
        self.cameras = [{"id": 7}, {"id": 8}]

    def __call__(self, name, *args):
        self.calls.append((name, args))
        if name == "actor.list":
            return list(self.actors)
        if name == "actor.transform":
            return dict(self.transforms[args[1]])
        if name == "actor.set_transform":
            self.transforms[args[1]] = args[2]
            return None
        if name == "actor.set_visible":
            return None
        if name == "actor.create":
            self.actors.append({"id": 9, "guid": "g-9"})
            self.transforms[9] = {"position": [0.0, 0.0, 0.0],
                                  "rotation": {"pitch": 0.0, "yaw": 0.0, "roll": 0.0},
                                  "scale": [1.0, 1.0, 1.0]}
            return 9
        if name == "actor.info":
            return {"id": args[1], "guid": "g-9"}
        if name == "actor.destroy":
            return None
        if name == "actor.play_animation":
            return None
        if name == "camera.list":
            return list(self.cameras)
        if name == "camera.info":
            return {"pose": {"position": [0.0, 1.5, -4.0], "forward": [0.0, 0.0, 1.0],
                             "world_up": [0.0, 1.0, 0.0], "fov": 45.0}}
        if name == "camera.set_pose":
            return None
        if name == "camera.set_active":
            return None
        if name == "scene.play_sound":
            return 42
        raise AssertionError(f"unexpected call {name}")


def test_bridge_context_resolves_guids_and_calls_the_bridge():
    fake = FakeBridge()
    ctx = blueprint_runtime.BridgeContext(5, call=fake)

    assert ctx.position("g-1") == (1.0, 2.0, 3.0)
    ctx.move_actor("g-1", 0.0, 1.0, 0.0)
    assert fake.transforms[3]["position"] == [1.0, 3.0, 3.0]

    ctx.set_visible("g-1", False)
    ctx.play_sound("a.wav", "g-1", False, 1.0)
    ctx.switch_camera(1)
    sound = [args for name, args in fake.calls if name == "scene.play_sound"][0]
    assert sound[1]["source"] == 3
    assert ("camera.set_active", (5, 8)) in fake.calls


def test_bridge_context_ignores_an_unknown_guid(caplog):
    fake = FakeBridge()
    ctx = blueprint_runtime.BridgeContext(5, call=fake)
    with caplog.at_level(logging.WARNING, logger="blueprint"):
        ctx.move_actor("g-missing", 1.0, 0.0, 0.0)
        ctx.set_visible("g-missing", True)
    assert not [name for name, _ in fake.calls if name == "actor.set_transform"]
    assert "event=blueprint.actor_missing" in caplog.text


def test_bridge_context_writes_rotation_scale_and_animation():
    fake = FakeBridge()
    ctx = blueprint_runtime.BridgeContext(5, call=fake)

    ctx.set_rotation("g-1", 0.1, 0.2, 0.3)
    assert fake.transforms[3]["rotation"] == {"pitch": 0.1, "yaw": 0.2, "roll": 0.3}

    ctx.set_scale("g-1", 2.0, 2.0, 2.0)
    assert fake.transforms[3]["scale"] == [2.0, 2.0, 2.0]

    ctx.play_animation("g-1", "Run", 0.2)
    assert ("actor.play_animation", (5, 3, "Run", 0.2)) in fake.calls


def test_bridge_context_creates_and_destroys_an_actor():
    fake = FakeBridge()
    ctx = blueprint_runtime.BridgeContext(5, call=fake)

    guid = ctx.create_actor("wolf.fbx", 1.0, 2.0, 3.0)
    assert guid == "g-9"
    created = [args for name, args in fake.calls if name == "actor.create"][0]
    assert created[1]["geometry"]["model"] == "wolf.fbx"

    ctx.destroy_actor("g-9")
    assert ("actor.destroy", (5, 9)) in fake.calls

def test_bridge_context_drives_the_camera():
    fake = FakeBridge()
    ctx = blueprint_runtime.BridgeContext(5, call=fake)

    assert ctx.cameras() == [{"id": 7}, {"id": 8}]
    assert ctx.camera_pose(7)["forward"] == [0.0, 0.0, 1.0]

    ctx.set_camera_pose(7, (1.0, 2.0, 3.0), (0.0, 0.0, 1.0), fov=60.0)
    assert ("camera.set_pose", (5, 7, {
        "position": [1.0, 2.0, 3.0],
        "forward": [0.0, 0.0, 1.0],
        "world_up": [0.0, 1.0, 0.0],
        "fov": 60.0,
    })) in fake.calls

def test_interact_dispatches_to_the_interact_handler(tmp_path):
    write_module(
        tmp_path,
        [
            node("on_interact", "n1"), node("log", "n2", {"TEXT": "interacted"}),
        ],
        [edge("e1", "n1", "then", "n2", "exec")],
    )
    ctx = FakeContext()
    runtime = blueprint_runtime.BlueprintRuntime(ctx)
    runtime.load(tmp_path)

    runtime.interact({"target": "g-1", "name": "Wolf"})
    assert ctx.logs == ["interacted"]


def test_win_and_lose_report_the_game_state():
    states = []
    ctx = blueprint_runtime.BridgeContext(5, call=FakeBridge(),
                                          on_game_state=states.append)
    ctx.win()
    ctx.lose()
    assert states == ["won", "lost"]


def test_bridge_context_lists_scene_actors():
    ctx = blueprint_runtime.BridgeContext(5, call=FakeBridge())
    assert ctx.actors() == [{"id": 3, "guid": "g-1"}]


def test_broadcast_dispatches_to_message_handlers(tmp_path):
    write_module(
        tmp_path,
        [
            node("on_message", "n1", {"MESSAGE": "ping"}),
            node("log", "n2", {"TEXT": "got ping"}),
        ],
        [edge("e1", "n1", "then", "n2", "exec")],
    )
    ctx = FakeContext()
    runtime = blueprint_runtime.BlueprintRuntime(ctx)
    runtime.load(tmp_path)

    runtime.message({"message": "ping"})
    assert ctx.logs == ["got ping"]


def test_mouse_events_dispatch_to_handlers(tmp_path):
    write_module(
        tmp_path,
        [
            node("on_mouse_down", "n1", {"BUTTON": "left"}),
            node("log", "n2", {"TEXT": "click"}),
        ],
        [edge("e1", "n1", "then", "n2", "exec")],
    )
    ctx = FakeContext()
    runtime = blueprint_runtime.BlueprintRuntime(ctx)
    runtime.load(tmp_path)

    runtime.mouse_down({"button": "left"})
    assert ctx.logs == ["click"]


def test_hud_and_broadcast_callbacks_reach_the_game():
    calls = []
    ctx = blueprint_runtime.BridgeContext(
        5, call=FakeBridge(),
        on_hud=lambda slot, text: calls.append(("hud", slot, text)),
        on_broadcast=lambda message: calls.append(("message", message)))
    ctx.set_hud("分数", "1")
    ctx.broadcast("ping")
    assert calls == [("hud", "分数", "1"), ("message", "ping")]


def test_animation_and_asset_events_dispatch_to_handlers(tmp_path):
    write_module(
        tmp_path,
        [
            node("on_asset_ready", "n1"), node("log", "n2", {"TEXT": "ready"}),
            node("on_animation_end", "n3"), node("log", "n4", {"TEXT": "ended"}),
        ],
        [
            edge("e1", "n1", "then", "n2", "exec"),
            edge("e2", "n3", "then", "n4", "exec"),
        ],
    )
    ctx = FakeContext()
    runtime = blueprint_runtime.BlueprintRuntime(ctx)
    runtime.load(tmp_path)

    assert runtime.has_handlers("asset_ready")
    runtime.asset_ready({"target": "g-1"})
    runtime.animation_end({"target": "g-1"})
    assert ctx.logs == ["ready", "ended"]
