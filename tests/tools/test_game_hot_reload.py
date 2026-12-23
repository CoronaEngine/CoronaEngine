"""In-process hot reload: GameRuntime notices blueprint file changes and reloads modules."""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import game_runtime  # noqa: E402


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
    def __init__(self):
        self.events = []
        self.modes = []

    def take(self):
        events, self.events = self.events, []
        return events

    def set_mode(self, mode):
        self.modes.append(mode)


def write_module(directory, text):
    folder = Path(directory) / "blueprints"
    folder.mkdir(parents=True, exist_ok=True)
    path = folder / "bp-hot.py"
    path.write_text(
        "__blueprint_id__ = 'bp-hot'\n"
        "__blueprint_name__ = 'hot'\n"
        "def key(ctx, event):\n"
        f"    ctx.log({text!r})\n"
        "HANDLERS = {'key_down': [key]}\n",
        encoding="utf-8",
    )
    return path


def make_runtime(project, clock, opens):
    feed = FakeInput()
    context = FakeContext()

    def open_project(path):
        opens.append(path)
        return {"scene": 9, "project_path": str(path)}

    runtime = game_runtime.GameRuntime(
        request_exit=FakeEngine().exit, open_project=open_project,
        context_factory=lambda _scene: context, take_input=feed.take,
        set_input_mode=feed.set_mode, clock=clock, scan_interval=0.1,
        reload_debounce=0.05)
    info = runtime.start(project)
    return runtime, context, feed, info


def press(runtime, feed, code="KeyE"):
    feed.events.append({"kind": "keyDown", "code": code})
    runtime.update()


def test_a_changed_blueprint_is_reloaded_after_the_debounce_window(tmp_path):
    write_module(tmp_path, "v1")
    now = [0.0]
    opens = []
    runtime, context, feed, info = make_runtime(tmp_path, lambda: now[0], opens)
    assert info["modules"] == 1

    write_module(tmp_path, "v2")
    now[0] = 0.2
    press(runtime, feed)
    assert context.logs == ["v1"]

    now[0] = 0.3
    press(runtime, feed)
    assert context.logs == ["v1", "v2"]
    assert len(opens) == 1


def test_an_unchanged_blueprint_is_not_reloaded(tmp_path):
    write_module(tmp_path, "same")
    now = [0.0]
    opens = []
    runtime, context, feed, info = make_runtime(tmp_path, lambda: now[0], opens)

    module = runtime.runtime.modules[0]
    now[0] = 0.5
    press(runtime, feed)
    now[0] = 1.0
    press(runtime, feed)

    assert runtime.runtime.modules == [module]
    assert context.logs == ["same", "same"]
    assert len(opens) == 1


def test_invalid_blueprint_keeps_the_running_version(tmp_path):
    write_module(tmp_path, "good")
    now = [0.0]
    opens = []
    runtime, context, feed, info = make_runtime(tmp_path, lambda: now[0], opens)

    (Path(tmp_path) / "blueprints" / "bp-hot.py").write_text(
        "def broken(:\n", encoding="utf-8")
    now[0] = 0.2
    press(runtime, feed)
    now[0] = 0.3
    press(runtime, feed)

    assert context.logs == ["good", "good"]
    assert runtime.runtime.module_ids() == ["bp-hot"]
