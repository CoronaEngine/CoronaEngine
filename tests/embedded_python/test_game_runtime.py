"""The game runtime: open the project, load blueprints, feed engine input, tick every frame.

Gameplay input arrives as engine events (one queue drain per frame); UI mode hands input
back to the Web page and the queue stays empty. These tests drive the event list directly.
"""
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import blueprint_codegen  # noqa: E402
import game_runtime  # noqa: E402
from errors import BridgeError  # noqa: E402


class FakeContext:
    def __init__(self):
        self.logs = []

    def log(self, text):
        self.logs.append(text)

    def wait(self, seconds):
        yield float(seconds)


class FakeEngine:
    def __init__(self):
        self.calls = []

    def exit(self):
        self.calls.append(("engine.exit", ()))
        return None


class FakeInput:
    """Stands in for the engine queue and the input-mode setter."""

    def __init__(self):
        self.events = []
        self.modes = []

    def take(self):
        events, self.events = self.events, []
        return events

    def set_mode(self, mode):
        self.modes.append(mode)


def node(node_type, node_id, fields=None):
    return {"id": node_id, "type": node_type, "position": {"x": 0, "y": 0},
            "fields": dict(fields or {})}


def edge(edge_id, source, source_port, target, target_port):
    return {"id": edge_id, "source": source, "sourcePort": source_port,
            "target": target, "targetPort": target_port}


def write_blueprint(project, nodes, edges=None, blueprint_id="bp-game-000001"):
    compiled = blueprint_codegen.compile_graph(
        {"version": 1, "nodes": nodes, "edges": list(edges or [])}, [],
        blueprint_id=blueprint_id, blueprint_name="游戏")
    assert compiled["ok"], compiled["diagnostics"]
    folder = Path(project) / "blueprints"
    folder.mkdir(parents=True, exist_ok=True)
    (folder / f"{blueprint_id}.py").write_text(compiled["source"], encoding="utf-8")


def make_runtime(project, nodes, edges=None, scene=3, *, set_text_input=None):
    write_blueprint(project, nodes, edges)
    context = FakeContext()
    engine = FakeEngine()
    feed = FakeInput()
    runtime = game_runtime.GameRuntime(
        request_exit=engine.exit,
        open_project=lambda path: {"scene": scene, "project_path": str(path)},
        context_factory=lambda _scene: context,
        take_input=feed.take,
        set_input_mode=feed.set_mode,
        set_text_input=set_text_input,
    )
    info = runtime.start(project)
    return runtime, context, engine, feed, info


def test_start_opens_the_project_and_runs_start_handlers(tmp_path):
    runtime, context, engine, feed, info = make_runtime(
        tmp_path,
        [node("on_start", "n1"), node("log", "n2", {"TEXT": "started"})],
        [edge("e1", "n1", "then", "n2", "exec")],
    )

    assert info["scene"] == 3
    assert info["modules"] == 1
    assert info["error"] is None
    assert info["ui"] is False
    assert context.logs == ["started"]
    assert engine.calls == []


def test_key_events_from_the_queue_drive_blueprints(tmp_path):
    runtime, context, engine, feed, info = make_runtime(
        tmp_path,
        [
            node("on_key_down", "n1", {"KEY": "KeyE"}), node("log", "n2", {"TEXT": "down"}),
            node("on_key_up", "n3", {"KEY": "KeyE"}), node("log", "n4", {"TEXT": "up"}),
        ],
        [
            edge("e1", "n1", "then", "n2", "exec"),
            edge("e2", "n3", "then", "n4", "exec"),
        ],
    )

    feed.events.append({"kind": "keyDown", "code": "KeyE"})
    runtime.update()
    assert context.logs == ["down"]

    feed.events.append({"kind": "keyUp", "code": "KeyE"})
    runtime.update()
    assert context.logs == ["down", "up"]


def test_escape_switches_to_ui_mode_and_menu_returns_to_gameplay(tmp_path):
    runtime, context, engine, feed, info = make_runtime(tmp_path, [node("on_start", "n1")])

    feed.events.append({"kind": "keyDown", "code": "Escape"})
    runtime.update()

    assert runtime.info()["ui"] is True
    assert feed.modes == [game_runtime.UI]

    runtime.menu({"open": False})
    assert runtime.info()["ui"] is False
    assert feed.modes == [game_runtime.UI, game_runtime.GAMEPLAY]


def test_mouse_events_are_kept_for_game_code(tmp_path):
    runtime, context, engine, feed, info = make_runtime(tmp_path, [node("on_start", "n1")])

    feed.events.append({"kind": "mouse", "event": "move", "x": 10.0, "y": 20.0,
                        "dx": 3.0, "dy": -1.5})
    runtime.update()

    assert runtime.mouse == {"x": 10.0, "y": 20.0, "dx": 3.0, "dy": -1.5, "button": ""}


def test_frame_ticks_the_executor(tmp_path):
    runtime, context, engine, feed, info = make_runtime(
        tmp_path,
        [node("on_tick", "n1"), node("log", "n2", {"TEXT": "tick"})],
        [edge("e1", "n1", "then", "n2", "exec")],
    )

    runtime.update()
    runtime.update()
    assert context.logs == ["tick", "tick"]


def test_quit_requests_engine_exit(tmp_path):
    runtime, context, engine, feed, info = make_runtime(tmp_path, [node("on_start", "n1")])

    released = []
    exit_engine = runtime._request_exit

    def on_exit():
        released.append(runtime.runtime is None and not runtime.trigger_ids)
        exit_engine()

    runtime._request_exit = on_exit
    runtime.quit()
    runtime.update()
    runtime.quit()
    assert released == [True]
    assert runtime.runtime is None
    assert ("engine.exit", ()) in engine.calls


def test_a_failed_start_is_reported_and_the_loop_stays_safe(tmp_path):
    engine = FakeEngine()
    feed = FakeInput()

    def refuse(_path):
        raise BridgeError("PROJECT_OPEN_FAILED", "no project")

    runtime = game_runtime.GameRuntime(
        request_exit=engine.exit, open_project=refuse, context_factory=lambda _scene: FakeContext(),
        take_input=feed.take, set_input_mode=feed.set_mode)
    info = runtime.start(tmp_path)

    assert info["error"] and "no project" in info["error"]
    runtime.update()  # must not raise without a runtime
    runtime.menu({"open": True})
    runtime.stop()


def test_prepare_defers_the_scene_until_the_first_frame(tmp_path):
    write_blueprint(tmp_path, [node("on_start", "n1"), node("log", "n2", {"TEXT": "started"})],
                    [edge("e1", "n1", "then", "n2", "exec")])
    calls = []
    context = FakeContext()
    feed = FakeInput()

    def open_project(path):
        calls.append(path)
        if len(calls) < 3:
            raise BridgeError("SERVICE_FAILED", "scene.create failed: ShuttingDown")
        return {"scene": 5, "project_path": str(path)}

    runtime = game_runtime.GameRuntime(
        request_exit=FakeEngine().exit, open_project=open_project, context_factory=lambda _scene: context,
        take_input=feed.take, set_input_mode=feed.set_mode)
    runtime.prepare(tmp_path)

    assert runtime.info()["scene"] is None
    runtime.update()  # 引擎未就绪：失败但保留重试
    runtime.update()
    assert runtime.info()["scene"] is None
    runtime.update()  # 第三次成功
    assert runtime.info()["scene"] == 5
    assert runtime.info()["modules"] == 1
    assert context.logs == ["started"]
    assert len(calls) == 3


def test_a_permanent_start_failure_is_not_retried(tmp_path):
    calls = []
    feed = FakeInput()

    def refuse(path):
        calls.append(path)
        raise BridgeError("PROJECT_OPEN_FAILED", "no project")

    runtime = game_runtime.GameRuntime(
        request_exit=FakeEngine().exit, open_project=refuse, context_factory=lambda _scene: FakeContext(),
        take_input=feed.take, set_input_mode=feed.set_mode)
    runtime.prepare(tmp_path)

    for _ in range(5):
        runtime.update()

    assert len(calls) == 1
    assert "no project" in (runtime.info()["error"] or "")


def test_game_info_reports_the_session(tmp_path):
    runtime, context, engine, feed, info = make_runtime(tmp_path, [node("on_start", "n1")])
    payload = game_runtime.GameRuntime.info(runtime)
    assert payload["project"] == str(tmp_path)
    assert payload["modules"] == 1
    assert payload["error"] is None
    assert payload["ui"] is False


def test_editor_play_uses_the_shared_input_mode(tmp_path):
    runtime, context, engine, feed, info = make_runtime(tmp_path, [node("on_start", "n1")])
    runtime._gameplay_mode = game_runtime.EDITOR_PLAY

    runtime.menu({"open": False})
    assert feed.modes == [game_runtime.EDITOR_PLAY]


def test_the_project_path_comes_from_the_environment(monkeypatch):
    monkeypatch.delenv("CORONA_GAME_PROJECT", raising=False)
    assert game_runtime.game_project_from_environment() is None
    monkeypatch.setenv("CORONA_GAME_PROJECT", "  D:/games/demo  ")
    assert game_runtime.game_project_from_environment() == "D:/games/demo"


def test_script_reads_frame_edges_and_order_without_consuming_events(tmp_path):
    scripts = tmp_path / "blueprints"
    scripts.mkdir()
    (scripts / "probe.py").write_text("""
def tick(ctx, dt):
    keys = ctx.input.keys
    ctx.log((keys.pressed("F3"), keys.held("F3"), keys.released("F3"),
             [sample["kind"] for sample in ctx.input.events]))

HANDLERS = {"tick": [tick]}
""", encoding="utf-8")
    runtime, ctx, _, feed, _ = make_runtime(tmp_path, [node("on_start", "n1")])
    feed.events = [{"kind": "keyDown", "code": "F3"},
                   {"kind": "keyDown", "code": "F3", "repeat": True},
                   {"kind": "keyUp", "code": "F3"}]
    runtime.update()
    assert ctx.logs == [(True, False, True, ["keyDown", "keyUp"])]
    assert ctx.input.keys.pressed("F3") and ctx.input.keys.released("F3")
    runtime.update()
    assert ctx.logs[-1] == (False, False, False, [])


def test_pointer_motion_buttons_and_wheel_have_independent_state(tmp_path):
    runtime, ctx, _, feed, _ = make_runtime(tmp_path, [node("on_start", "n1")])
    feed.events = [
        dict(kind="mouse", event="move", x=3, y=4, dx=1, dy=-3),
        dict(kind="mouse", event="down", button="x1"),
        dict(kind="mouse", event="wheel", dx=0.5, dy=1),
        dict(kind="mouse", event="move", x=6, y=6, dx=3, dy=2),
        dict(kind="mouse", event="wheel", dx=-1, dy=-0.25),
        dict(kind="mouse", event="up", button="x1"),
        dict(kind="mouse", event="down", button="right"),
    ]
    runtime.update()
    state = ctx.input
    assert state.buttons.pressed("x1") and state.buttons.released("x1")
    assert not state.buttons.held("x1") and state.buttons.held("right")
    assert state.mouse_position == (6, 6)
    assert state.mouse_delta == (4, -1) and state.wheel == (-0.5, 0.75)
    runtime.update()
    assert state.mouse_delta == state.wheel == (0, 0)
    assert state.mouse_position == (6, 6)
    assert state.buttons.held("right") and not state.buttons.pressed("right")


def test_focus_loss_cancels_state_and_pause_discards_queued_input(tmp_path):
    runtime, ctx, _, feed, _ = make_runtime(
        tmp_path, [node("on_key_down", "n1", {"KEY": "KeyA"}),
                   node("log", "n2", {"TEXT": "down"})],
        [edge("e", "n1", "then", "n2", "exec")])
    feed.events = [dict(kind="keyDown", code="KeyA"),
                   dict(kind="mouse", event="down", button="left")]
    runtime.update()
    runtime.update()
    assert ctx.input.keys.held("KeyA") and not ctx.input.keys.pressed("KeyA")
    feed.events = [dict(kind="mouse", event="move", dx=7), dict(kind="reset")]
    runtime.update()
    assert ctx.input.cancelled and not ctx.input.events
    assert not ctx.input.keys.held("KeyA") and not ctx.input.buttons.held("left")
    assert ctx.input.mouse_delta == (0, 0)
    feed.events = [dict(kind="keyDown", code="Escape"), dict(kind="keyDown", code="KeyA")]
    runtime.update()
    feed.events = [dict(kind="keyDown", code="KeyA")]
    runtime.update()
    runtime.set_ui_mode(False)
    assert ctx.logs == ["down"] and not ctx.input.keys.held("KeyA")
    assert not ctx.input.cancelled and not ctx.input.events


def test_physical_and_logical_keys_follow_distinct_layouts(tmp_path):
    game, ctx, _, feed, _ = make_runtime(tmp_path, [node("on_start", "n1")])
    feed.events = [dict(kind="keyDown", code="KeyZ", scancode="W", scancode_id=26)]
    game.update()
    state = ctx.input
    assert state.scancodes.pressed("W") and state.scancodes.held(26)
    assert state.keys.pressed("KeyZ") and not state.keys.held("KeyW")
    assert not state.scancodes.held("Z") and state.text == ""
    game.update()
    assert state.scancodes.held("W") and not state.scancodes.pressed("W")
    # Changing layout before release must not leave the old logical key down.
    feed.events = [dict(kind="keyUp", code="KeyW", scancode="W", scancode_id=26)]
    game.update()
    assert state.scancodes.released(26) and state.scancodes.released("W")
    assert state.keys.released("KeyZ") and not state.held_keys
    feed.events = [dict(kind="keyDown", code="KeyW")]
    game.update()
    assert state.keys.held("KeyW") and not state.scancodes.held("W")


def test_committed_text_is_opt_in_and_frame_local(tmp_path):
    requests = []
    game, ctx, _, feed, _ = make_runtime(tmp_path, [node("on_start", "n1")],
                                         set_text_input=requests.append)
    state = ctx.input
    feed.events = [dict(kind="text", text="ignored")]
    game.update()
    assert not state.text and not state.events
    state.start_text_input()
    state.start_text_input()
    feed.events = [dict(kind="keyDown", code="KeyN", scancode="N"),
                   dict(kind="editing", text="nihao"), dict(kind="text", text="你好"),
                   dict(kind="text", text="🌲!"), dict(kind="keyDown", code="Escape")]
    game.update()
    assert state.text_active and not game.paused and requests == [True]
    assert state.text == "你好🌲!" and state.scancodes.held("N")
    assert [e["text"] for e in state.events if e["kind"] == "text"] == ["你好", "🌲!"]
    game.update()
    assert state.text == "" and state.text_active
    feed.events = [dict(kind="text", text="a"), dict(kind="reset"), dict(kind="text", text="b")]
    game.update()
    assert state.cancelled and not state.text_active and not state.text
    assert not state.scancodes.held("N") and requests == [True, False]
    state.start_text_input()
    game.stop()
    assert requests == [True, False, True, False]
