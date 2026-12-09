"""The generated module contract, executable before the game runtime exists.

``tests/tools/fixtures/blueprint_sample.py`` is the spec's sample module (plus one
variable write before the wait). The runtime that will load generated blueprints must
satisfy the same contract these tests pin: four handler keys, a line map that points at
real statements, generators resumed once per frame, and variables that survive calls.
"""
import importlib.util
from pathlib import Path

import pytest

FIXTURE = Path(__file__).resolve().parent / "fixtures" / "blueprint_sample.py"
HANDLER_KEYS = {"start", "tick", "key_down", "key_up"}


class FakeContext:
    """The subset of the runtime context the sample module calls."""

    def __init__(self):
        self.logs = []
        self.visible = []

    def log(self, text):
        self.logs.append(text)

    def wait(self, seconds):
        yield

    def set_visible(self, guid, value):
        self.visible.append((guid, value))


@pytest.fixture
def sample():
    spec = importlib.util.spec_from_file_location("blueprint_sample", FIXTURE)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_handlers_have_the_four_event_keys(sample):
    assert set(sample.HANDLERS) == HANDLER_KEYS
    handlers = [handler for handlers in sample.HANDLERS.values() for handler in handlers]
    assert handlers
    assert all(callable(handler) for handler in handlers)
    assert sample.__blueprint_id__ == "bp-3f9c2a-7k1d0q"


def test_line_map_points_at_real_statements(sample):
    lines = FIXTURE.read_text(encoding="utf-8").splitlines()
    expected = {
        16: "score = 0",
        17: 'ctx.log("游戏开始")',
        21: 'ctx.log("胜利")',
        27: "score = score + (1)",
        29: 'ctx.set_visible("8f2a…-guid", False)',
    }
    assert sample.__line_map__ == {16: "n1", 17: "n2", 21: "n3", 27: "n4", 29: "n5"}
    for line, statement in expected.items():
        assert lines[line - 1].strip() == statement, f"line {line}"


def test_the_key_handler_is_a_generator_that_resumes_after_wait(sample):
    ctx = FakeContext()
    step = sample.key_down_1(ctx, {"code": "KeyE"})

    assert sample.score == 0
    next(step)
    assert sample.score == 1
    assert ctx.visible == []

    # 最后一帧的 next() 会先把 yield 之后的语句跑完，再抛 StopIteration：运行时要
    # 把 StopIteration 当作"这次调用结束"，而不是异常。
    with pytest.raises(StopIteration):
        next(step)
    assert ctx.visible == [("8f2a…-guid", False)]
