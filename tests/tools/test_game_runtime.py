"""The game runtime: open the project, load blueprints, feed input, tick every frame.

It reuses the editor's Python host and the existing signal channel: the game page sends one
input-state payload per frame, this module diffs it into key edges and drives the executor.
"""
import os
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

    def __call__(self, name, *args):
        self.calls.append((name, args))
        return None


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
    runtime = game_runtime.GameRuntime(
        call=engine,
        open_project=lambda path: {"scene": scene, "project_path": str(path)},
        context_factory=lambda _scene: context,
    )
    info = runtime.start(project)
    return runtime, context, engine, info


def test_start_opens_the_project_and_runs_start_handlers(tmp_path):
    runtime, context, engine, info = make_runtime(
        tmp_path,
        [node("on_start", "n1"), node("log", "n2", {"TEXT": "started"})],
        [edge("e1", "n1", "then", "n2", "exec")],
    )

    assert info["scene"] == 3
    assert info["modules"] == 1
    assert info["error"] is None
    assert context.logs == ["started"]
    assert engine.calls == []


def test_input_state_becomes_key_edges(tmp_path):
    runtime, context, engine, info = make_runtime(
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

    runtime.apply_input({"keys": ["KeyE"]})
    assert context.logs == ["down"]
    # 按住不放不会重复触发：页面每帧发的是状态，不是事件。
    runtime.apply_input({"keys": ["KeyE"]})
    assert context.logs == ["down"]
    runtime.apply_input({"keys": []})
    assert context.logs == ["down", "up"]


def test_frame_ticks_the_executor(tmp_path):
    runtime, context, engine, info = make_runtime(
        tmp_path,
        [node("on_tick", "n1"), node("log", "n2", {"TEXT": "tick"})],
        [edge("e1", "n1", "then", "n2", "exec")],
    )

    runtime.update()
    runtime.update()
    assert context.logs == ["tick", "tick"]


def test_quit_requests_engine_exit(tmp_path):
    runtime, context, engine, info = make_runtime(tmp_path, [node("on_start", "n1")])

    runtime.quit()
    assert ("engine.exit", ()) in engine.calls


def test_a_failed_start_is_reported_and_the_loop_stays_safe(tmp_path):
    engine = FakeEngine()

    def refuse(_path):
        raise BridgeError("PROJECT_OPEN_FAILED", "no project")

    runtime = game_runtime.GameRuntime(
        call=engine, open_project=refuse, context_factory=lambda _scene: FakeContext())
    info = runtime.start(tmp_path)

    assert info["error"] and "no project" in info["error"]
    runtime.update()  # must not raise without a runtime
    runtime.apply_input({"keys": ["KeyE"]})
    runtime.stop()


def test_game_info_reports_the_session(tmp_path):
    runtime, context, engine, info = make_runtime(tmp_path, [node("on_start", "n1")])
    payload = game_runtime.GameRuntime.info(runtime)
    assert payload["project"] == str(tmp_path)
    assert payload["modules"] == 1
    assert payload["error"] is None


def test_the_project_path_comes_from_the_environment(monkeypatch):
    monkeypatch.delenv("CORONA_GAME_PROJECT", raising=False)
    assert game_runtime.game_project_from_environment() is None
    monkeypatch.setenv("CORONA_GAME_PROJECT", "  D:/games/demo  ")
    assert game_runtime.game_project_from_environment() == "D:/games/demo"


def test_prepare_defers_the_scene_until_the_first_frame(tmp_path):
    write_blueprint(tmp_path, [node("on_start", "n1"), node("log", "n2", {"TEXT": "started"})],
                    [edge("e1", "n1", "then", "n2", "exec")])
    calls = []
    context = FakeContext()

    def open_project(path):
        calls.append(path)
        if len(calls) < 3:
            raise BridgeError("SERVICE_FAILED", "scene.create failed: ShuttingDown")
        return {"scene": 5, "project_path": str(path)}

    runtime = game_runtime.GameRuntime(
        call=FakeEngine(), open_project=open_project, context_factory=lambda _scene: context)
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

    def refuse(path):
        calls.append(path)
        raise BridgeError("PROJECT_OPEN_FAILED", "no project")

    runtime = game_runtime.GameRuntime(
        call=FakeEngine(), open_project=refuse, context_factory=lambda _scene: FakeContext())
    runtime.prepare(tmp_path)

    for _ in range(5):
        runtime.update()

    assert len(calls) == 1
    assert "no project" in (runtime.info()["error"] or "")
