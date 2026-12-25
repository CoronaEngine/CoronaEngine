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


def make_runtime(project, nodes, edges=None, scene=3):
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
