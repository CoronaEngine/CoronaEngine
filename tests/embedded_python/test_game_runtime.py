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

def test_independent_input_and_event_metadata(tmp_path):
    (tmp_path / "game.json").write_text('{"input":{"defaults":false}}')
    game, ctx, _, feed, info = make_runtime(tmp_path, [node("on_start", "n1")])
    assert not info["error"] and game.controller is None
    state = ctx.input
    assert state.mouse.mode == "absolute"
    received = []
    game.runtime.key_down = received.append
    game.runtime.mouse_down = received.append
    feed.events = [
        dict(kind="keyDown", code="Escape", scancode="Escape", timestamp_ns=123, modifier_mask=3),
        dict(kind="mouse", event="down", button="left", x=50, y=30, clicks=2,
             viewport_x=10, viewport_y=10, viewport_width=80, viewport_height=80,
             scale_x=2, scale_y=2, modifier_mask=1),
        dict(kind="keyUp", code="Escape", modifier_mask=0)]
    game.update()
    assert not game.paused and not state.modifiers.ctrl
    assert received[0]["timestamp_ns"] == 123 and received[0]["modifiers"]["shift"]
    assert received[1]["clicks"] == 2 and received[1]["modifiers"]["ctrl"]
    assert state.mouse.viewport_position == (40, 20)
    assert state.mouse.normalized_position == (0.5, 0.25)
    assert state.mouse.pixel_position == (100, 60) and state.mouse.inside_viewport
    state.mouse.set_viewport(60, 10, 80, 80)
    assert not state.mouse.inside_viewport
    state.mouse.mode = "relative"
    game.set_ui_mode(True)
    game.set_ui_mode(False)
    assert state.mouse.mode == "relative"


def test_script_mouse_requests_and_cancel():
    from input_state import InputState
    import pytest
    requests, warps = [], []
    state = InputState(set_mouse=lambda *args: requests.append(args),
                       warp_mouse=lambda *args: warps.append(args))
    mouse = state.mouse
    mouse.mode = "absolute"
    mouse.visible = False
    mouse.confined = True
    mouse.cursor = "pointer"
    assert requests[-1][:4] == (False, False, True, "pointer")
    mouse.set_position(3, 4)
    assert warps == [(3, 4)]
    mouse.set_cursor_rgba(1, 1, b"1234")
    assert requests[-1][4] == b"1234"
    with pytest.raises(ValueError):
        mouse.set_cursor_rgba(2, 2, b"1234")
    with pytest.raises(ValueError):
        mouse.mode = "invalid"
    state.apply(dict(kind="keyDown", code="ShiftLeft"))
    assert state.modifiers.shift
    state.apply(dict(kind="reset"))
    assert not state.modifiers.shift and mouse.confined and state.cancelled


def test_pointer_geometry_changes_and_repeat_are_not_new_presses():
    from input_state import InputState
    state = InputState()
    state.apply(dict(kind="pointerState", x=40, y=50, viewport_width=80, viewport_height=100,
                     scale_x=1.5, scale_y=2, modifier_mask=16))
    assert state.mouse.pixel_position == (60, 100) and state.modifiers.caps_lock
    assert state.mouse.normalized_position == (0.5, 0.5) and not state.events
    state.apply(dict(kind="pointerState", event="leave"))
    assert not state.mouse.inside_viewport
    state.apply(dict(kind="keyDown", code="KeyA"))
    state.begin_frame()
    state.key_repeat = True
    assert not state.apply(dict(kind="keyDown", code="KeyA", repeat=True))
    assert state.events[0]["repeat"] and not state.keys.pressed("KeyA")


def test_public_injection_record_replay_and_stats(tmp_path):
    import pytest
    game, ctx, _, feed, _ = make_runtime(tmp_path, [node("on_start", "n1")])
    state = ctx.input
    state.live_enabled = False
    state.start_text_input()
    state.start_recording()
    batch = [dict(kind="keyDown", code="KeyQ", timestamp_ns=56, device_id=3, scancode="Q"),
             dict(kind="mouse", event="move", x=32, y=16, dx=3, dy=2),
             dict(kind="text", text="林")]
    state.inject_many(batch)
    batch[0]["code"] = "KeyB"
    state.inject(dict(kind="keyUp", code="KeyQ", scancode="Q"), frame=state.frame_id + 3)
    feed.events = [dict(kind="keyDown", code="Escape")]
    game.update()
    assert not game.paused and state.keys.pressed("KeyQ") and state.text == "林"
    assert state.mouse.delta == (3, 2) and state.events[0]["source"] == "synthetic"
    assert state.events[0]["frame_id"] == state.frame_id
    assert state.events[0]["sequence"] < state.events[1]["sequence"]
    game.update()
    assert state.keys.held("KeyQ") and not state.events
    game.update()
    assert state.keys.released("KeyQ")
    path = tmp_path / "录制.json"
    clip = state.stop_recording(path)
    assert len(clip["frames"]) == 3 and clip["format"] == "corona.input/1"
    assert state.stats.injected == 4 and state.stats.processing_time_ms >= 0
    state.live_enabled = True
    state.stop_text_input()
    state.play(path)
    feed.events = [dict(kind="keyDown", code="Escape")]
    game.update()
    assert not game.paused and state.events[0]["source"] == "replay"
    assert state.events[0]["timestamp_ns"] == 56 and state.events[0]["device_id"] == 3
    assert state.text == "林" and state.scancodes.held("Q")
    state.pause_replay()
    game.update()
    assert state.keys.held("KeyQ") and not state.events
    state.step_replay()
    game.update()
    assert not state.events and state.keys.held("KeyQ")
    state.resume_replay()
    game.update()
    assert state.keys.released("KeyQ") and state.stats.replayed == 4
    game.update()
    assert not state.replaying and not state.text_active
    with pytest.raises(ValueError):
        state.inject(dict(kind="mouse", event="move", x=float("nan")))
    with pytest.raises(ValueError):
        state.play({"format":"corona.input/2", "frames":[]})


def test_replay_speed_cancel_and_held_cleanup(tmp_path):
    import pytest
    game, ctx, _, feed, _ = make_runtime(tmp_path, [node("on_start", "n1")])
    state = ctx.input
    now = [10.0]
    game._clock = lambda: now[0]
    state.start_recording()
    state.inject(dict(kind="keyDown", code="KeyQ"))
    game.update()
    now[0] += 1
    state.inject(dict(kind="mouse", event="down", button="left"))
    game.update()
    clip = state.stop_recording()
    state.play(clip, speed=2)
    game.update()
    assert state.keys.held("KeyQ") and not state.buttons.held("left")
    with pytest.raises(RuntimeError):
        state.inject(dict(kind="keyUp", code="KeyQ"))
    now[0] += .5
    game.update()
    assert state.buttons.pressed("left")
    game.update()
    assert not state.keys.held("KeyQ") and not state.buttons.held("left")
    state.play(clip)
    game.update()
    feed.events = [dict(kind="reset")]
    game.update()
    assert state.cancelled and not state.replaying and not state.keys.held("KeyQ")
    state.inject(dict(kind="keyDown", code="KeyX"), frame=state.frame_id + 2)
    game.set_ui_mode(True)
    game.set_ui_mode(False)
    game.update()
    game.update()
    assert not state.keys.held("KeyX")


def test_replay_mid_hold_restores_state_without_extra_press(tmp_path):
    game, ctx, _, _, _ = make_runtime(tmp_path, [node("on_start", "n1")])
    state = ctx.input
    state.mouse.set_viewport(10, 10, 80, 80)
    state.inject_many([dict(kind="keyDown", code="KeyZ", scancode="W", scancode_id=26),
                       dict(kind="mouse", event="down", button="left", x=50, y=50, modifier_mask=2)])
    game.update()
    state.start_recording()
    game.update()
    state.inject(dict(kind="keyUp", code="KeyW", scancode="W", scancode_id=26))
    game.update()
    clip = state.stop_recording()
    state.mouse.reset_viewport()
    state.play(clip)
    game.update()
    assert state.keys.held("KeyZ") and state.scancodes.held(26) and not state.keys.pressed("KeyZ")
    assert state.buttons.held("left") and state.modifiers.shift and not state.events
    assert state.mouse.normalized_position == (0.5, 0.5)
    game.update()
    assert state.keys.released("KeyZ") and state.scancodes.released("W")
    state.stop_replay()
    assert not state.buttons.held("left") and state.mouse.normalized_position is None


def test_injection_limits_and_bad_replay_are_atomic(tmp_path):
    import pytest
    game, ctx, _, _, _ = make_runtime(tmp_path, [node("on_start", "n1")])
    state = ctx.input
    key = dict(kind="keyDown", code="KeyX")
    with pytest.raises(ValueError):
        state.inject_many([key, dict(kind="mouse", event="bad")])
    with pytest.raises(OverflowError):
        state.inject_many([key] * 4097)
    game.update()
    assert state.stats.pending == 0 and not state.keys.held("KeyX")
    state.inject(key)
    game.update()
    with pytest.raises(ValueError):
        state.play({"format":"corona.input/1", "frames":[
            {"time":0, "mode":"absolute", "events":[dict(kind="keyUp", code=[])]}]})
    assert not state.replaying and state.keys.held("KeyX")


def test_isolation_switch_and_replay_stop_inside_callback(tmp_path):
    game, ctx, _, feed, _ = make_runtime(tmp_path, [node("on_start", "n1")])
    state = ctx.input
    feed.events = [dict(kind="keyDown", code="KeyR")]
    game.update()
    assert state.keys.held("KeyR")
    state.live_enabled = False
    assert not state.keys.held("KeyR")
    state.start_recording()
    state.inject_many([dict(kind="keyDown", code="KeyA"), dict(kind="keyDown", code="KeyB")])
    game.update()
    state.play(state.stop_recording())
    seen = []

    def stop(event):
        seen.append(event["code"])
        state.stop_replay()

    game.runtime.key_down = stop
    game.update()
    assert seen == ["KeyA"] and not state.held_keys and state.stats.replayed == 1
