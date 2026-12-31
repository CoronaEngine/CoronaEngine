"""The executor that runs generated blueprint modules.

Generated handlers operate on reflected objects and map exceptions back to graph nodes.
"""
import json
import logging
from types import SimpleNamespace as NS
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import blueprint_codegen  # noqa: E402
import blueprint_runtime  # noqa: E402
import blueprint_sdk  # noqa: E402


@pytest.fixture(autouse=True)
def reflected_sdk(monkeypatch):
    blueprint_sdk.install(monkeypatch)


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


def reflected_context():
    def vec3(x, y, z):
        return NS(x=x, y=y, z=z)

    actor = NS(id=3, guid="g-1", name="Box", visible=True, position=vec3(1, 2, 3),
               transform=NS(), bounds=NS(min=vec3(0, 0, 2), max=vec3(2, 2, 4)))
    scene = NS(id=5, actors=[actor], cameras=[NS(id=7), NS(id=8)])
    scene.actor_by_guid = lambda guid: next((a for a in scene.actors if a.guid == guid), None)
    sdk = NS(vec3=vec3, actor_desc=NS, geometry_desc=NS, transform=NS, sound_desc=NS,
             rotation=lambda pitch, yaw, roll: NS(pitch=pitch, yaw=yaw, roll=roll))
    return blueprint_runtime.BlueprintContext(scene, sdk=sdk)


def run_actions(directory, ctx, actions):
    nodes = [node("on_start", "start")] + [node(kind, str(i), fields)
                                           for i, (kind, fields) in enumerate(actions)]
    edges = [edge(str(i), a["id"], "then", b["id"], "exec")
             for i, (a, b) in enumerate(zip(nodes, nodes[1:]))]
    write_module(directory, nodes, edges)
    runtime = blueprint_runtime.BlueprintRuntime(ctx)
    assert runtime.load(directory) == 1
    runtime.start()
    return runtime


def test_generated_actions_use_reflected_objects(tmp_path):
    ctx = reflected_context()
    actor = ctx.actor("g-1")
    calls = []
    actor.play_animation = lambda *args: calls.append(args)
    ctx.scene.play_sound = lambda sound, source: calls.append((sound.path, source))
    ctx.scene.cameras[1].activate = lambda: calls.append("active")
    run_actions(tmp_path, ctx, [
        ("move_actor", {"ACTOR": "g-1", "DY": 3}),
        ("set_rotation", {"ACTOR": "g-1", "YAW": 0.5}),
        ("set_scale", {"ACTOR": "g-1", "SX": 2, "SY": 2, "SZ": 2}),
        ("set_visible", {"ACTOR": "g-1", "VISIBLE": "false"}),
        ("play_animation", {"ACTOR": "g-1", "CLIP": "Run", "BLEND": 0.2}),
        ("play_sound", {"PATH": "a.wav", "SOURCE": "g-1"}),
        ("switch_camera", {"CAMERA_INDEX": 1})])
    assert actor.position.y == 5 and actor.rotation.yaw == 0.5
    assert actor.transform.scale.x == 2 and actor.visible is False
    assert calls == [("Run", 0.2), ("a.wav", 3), "active"]


def test_action_exception_maps_to_node(tmp_path, caplog):
    ctx = reflected_context()

    def fail():
        raise RuntimeError("destroy failed")

    ctx.actor("g-1").destroy = fail
    run_actions(tmp_path, ctx, [("destroy_actor", {"ACTOR": "g-1"})])
    assert "node=0 detail=destroy failed" in caplog.text


def test_graph_variables_do_not_conflict_with_generated_locals(tmp_path):
    ctx = reflected_context()
    write_module(tmp_path, [node("on_start", "start"),
                            node("set_visible", "a", {"ACTOR": "g-1", "VISIBLE": "false"}),
                            node("log", "b"), node("get_var", "v", {"VAR": "_bp_actor"})],
                 [edge("e1", "start", "then", "a", "exec"), edge("e2", "a", "then", "b", "exec"),
                  edge("e3", "v", "value", "b", "TEXT")],
                 variables=[{"name": "_bp_actor", "type": "number", "value": 7}])
    messages = []
    ctx.log = messages.append
    runtime = blueprint_runtime.BlueprintRuntime(ctx)
    assert runtime.load(tmp_path) == 1
    runtime.start()
    assert messages == [7]


def test_missing_guid_skips_only_that_node(tmp_path, caplog):
    ctx = reflected_context()
    run_actions(tmp_path, ctx, [
        ("destroy_actor", {"ACTOR": "missing"}),
        ("set_visible", {"ACTOR": "g-1", "VISIBLE": "false"})])
    assert "blueprint.actor_missing" in caplog.text
    assert ctx.actor("g-1").visible is False


def test_create_and_destroy_use_descriptors(tmp_path):
    ctx = reflected_context()
    calls = []
    ctx.scene.create_actor = lambda desc: calls.append(desc)
    ctx.actor("g-1").destroy = lambda: calls.append("destroy")
    run_actions(tmp_path, ctx, [
        ("create_actor", {"MODEL": "wolf.fbx", "X": 1, "Y": 2, "Z": 3}),
        ("destroy_actor", {"ACTOR": "g-1"})])
    assert calls[0].geometry.model == "wolf.fbx" and calls[0].transform.position.z == 3
    assert calls[1] == "destroy"


def test_wait_resolves_replaced_actor(tmp_path):
    ctx = reflected_context()
    old = ctx.actor("g-1")
    runtime = run_actions(tmp_path, ctx, [
        ("set_visible", {"ACTOR": "g-1", "VISIBLE": "true"}),
        ("wait", {"SECONDS": 0.1}),
        ("set_visible", {"ACTOR": "g-1", "VISIBLE": "false"})])
    ctx.scene.actors = [NS(guid="g-1", visible=True)]
    runtime.tick(0.2)
    assert old.visible and not ctx.actor("g-1").visible


def test_v2_recompiles_in_memory_and_reloads_graph(tmp_path):
    ctx = reflected_context()
    file = tmp_path / "bp-test-000001.py"
    file.write_text("# Generated by the Corona editor blueprint compiler (v2).\nraise AssertionError()")
    original = file.read_bytes()
    graph = {"version": 1, "nodes": [node("on_start", "a"), node("set_visible", "b",
             {"ACTOR": "g-1", "VISIBLE": "false"})], "edges": [edge("e", "a", "then", "b", "exec")]}
    doc = {"id": file.stem, "format": "corona.blueprint/1", "graph": graph}
    sidecar = file.with_suffix(".json")
    sidecar.write_text(json.dumps(doc))
    runtime = blueprint_runtime.BlueprintRuntime(ctx)
    assert runtime.load(tmp_path) == 1
    runtime.start()
    assert not ctx.actor("g-1").visible
    graph["nodes"][1]["fields"]["VISIBLE"] = "true"
    sidecar.write_text(json.dumps(doc))
    assert runtime.reload_changed() == 1
    runtime.start()
    assert ctx.actor("g-1").visible and file.read_bytes() == original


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
    ctx = blueprint_runtime.BlueprintContext(NS(id=5), sdk=NS(),
                                          on_game_state=states.append)
    ctx.win()
    ctx.lose()
    assert states == ["won", "lost"]


def test_spatial_queries_use_reflected_bounds():
    ctx = reflected_context()
    assert ctx.raycast((1, 1, 0), (0, 0, 1)) == {"hit": True, "distance": 2, "target": "g-1"}
    assert ctx.overlap_sphere((1, 1, 3), 1) == [{"guid": "g-1", "name": "Box"}]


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
    ctx = blueprint_runtime.BlueprintContext(
        NS(id=5), sdk=NS(),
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
