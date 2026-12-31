"""The generated module contract, produced by the real generator.

The fixture is no longer hand-written: these tests compile a sample graph with
``blueprint_codegen``, execute the result and drive it with a fake context. The game
runtime must satisfy the same contract (four handler keys, a line map that points at
real statements, generators resumed once per frame, variables surviving calls).
"""
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import blueprint_codegen  # noqa: E402
import blueprint_sdk  # noqa: E402


@pytest.fixture(autouse=True)
def reflected_sdk(monkeypatch):
    blueprint_sdk.install(monkeypatch)


def _node(node_type, node_id, fields=None):
    return {"id": node_id, "type": node_type, "position": {"x": 0, "y": 0},
            "fields": dict(fields or {})}


def _edge(edge_id, source, source_port, target, target_port):
    return {"id": edge_id, "source": source, "sourcePort": source_port,
            "target": target, "targetPort": target_port}


SAMPLE = {
    "version": 1,
    "nodes": [
        _node("on_start", "n1"),
        _node("set_var", "n2", {"VAR": "score", "VALUE": 0}),
        _node("log", "n3", {"TEXT": "游戏开始"}),
        _node("on_key_down", "n5", {"KEY": "KeyE"}),
        _node("change_var", "n6", {"VAR": "score", "OP": "ADD", "VALUE": 1}),
        _node("wait", "n7", {"SECONDS": 0.2}),
        _node("set_visible", "n8", {"ACTOR": "g-1", "VISIBLE": "false"}),
    ],
    "edges": [
        _edge("e1", "n1", "then", "n2", "exec"),
        _edge("e2", "n2", "then", "n3", "exec"),
        _edge("e3", "n5", "then", "n6", "exec"),
        _edge("e4", "n6", "then", "n7", "exec"),
        _edge("e5", "n7", "then", "n8", "exec"),
    ],
}

VARIABLES = [{"name": "score", "value": 0, "type": "number"}]


class FakeContext:
    """The subset of the runtime context the sample module calls."""

    def __init__(self):
        self.logs = []
        self.visible = []

    def log(self, text):
        self.logs.append(text)

    def wait(self, seconds):
        yield

    def actor(self, guid):
        class Actor:
            def set_visible(_, value):
                self.visible.append((guid, value))

            visible = property(fset=set_visible)
        return Actor()


@pytest.fixture
def module():
    compiled = blueprint_codegen.compile_graph(
        SAMPLE, VARIABLES, blueprint_id="bp-sample-000001", blueprint_name="样例")
    assert compiled["ok"] is True
    namespace = {"__name__": "blueprint_sample"}
    exec(compiled["source"], namespace)  # the module must parse and load
    return compiled, namespace


def test_handlers_have_the_event_keys(module):
    _, namespace = module
    assert set(namespace["HANDLERS"]) == {"start", "tick", "key_down", "key_up", "interact", "message", "mouse_down", "mouse_up", "animation_end", "asset_ready", "trigger_enter", "trigger_exit"}
    handlers = [handler for handlers in namespace["HANDLERS"].values() for handler in handlers]
    assert handlers and all(callable(handler) for handler in handlers)
    assert namespace["__blueprint_id__"] == "bp-sample-000001"


def test_line_map_points_at_real_statements(module):
    compiled, namespace = module
    lines = compiled["source"].split("\n")
    assert namespace["__line_map__"] == compiled["line_map"]
    for line, node_id in compiled["line_map"].items():
        assert lines[line - 1].strip(), f"line {line} is blank"
        assert node_id in {"n2", "n3", "n6", "n7", "n8"}


def test_start_runs_once(module):
    _, namespace = module
    ctx = FakeContext()
    namespace["start_1"](ctx)
    assert ctx.logs == ["游戏开始"]
    assert namespace["score"] == 0


def test_the_key_handler_is_a_generator_that_resumes_after_wait(module):
    _, namespace = module
    ctx = FakeContext()
    step = namespace["key_down_1"](ctx, {"code": "KeyE"})
    assert namespace["score"] == 0

    next(step)  # global score; score = score + (1); then yield from ctx.wait(0.2)
    assert namespace["score"] == 1
    assert ctx.visible == []

    # 最后一帧的 next() 会先把 yield 之后的语句跑完，再抛 StopIteration：运行时要
    # 把 StopIteration 当作"这次调用结束"，而不是异常。
    with pytest.raises(StopIteration):
        next(step)
    assert ctx.visible == [("g-1", False)]
