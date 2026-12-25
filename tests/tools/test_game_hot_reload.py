"""In-process hot reload: GameRuntime notices blueprint file changes and reloads modules."""
import json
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


def make_runtime(project, clock, opens, **options):
    feed = FakeInput()
    context = FakeContext()

    def open_project(path):
        opens.append(path)
        return {"scene": 9, "project_path": str(path)}

    runtime = game_runtime.GameRuntime(
        request_exit=FakeEngine().exit, open_project=open_project,
        context_factory=lambda _scene: context, take_input=feed.take,
        set_input_mode=feed.set_mode, clock=clock, scan_interval=0.1,
        reload_debounce=0.05, **options)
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


def test_helper_reload_is_debounced_local_and_recovers_from_errors(tmp_path):
    path = write_module(tmp_path, "unused")
    helpers = path.parent / "helpers"
    helpers.mkdir()
    helper = helpers / "rules.py"
    helper.write_text("def message(): return 'one'", encoding="utf-8")
    path.write_text(
        "rules = load_helper('rules')\n"
        "def key(ctx, event): ctx.log(rules.message())\n"
        "HANDLERS = {'key_down': [key]}\n", encoding="utf-8")
    (path.parent / "other.py").write_text("HANDLERS = {}", encoding="utf-8")
    now = [0.0]
    runtime, context, feed, _ = make_runtime(tmp_path, lambda: now[0], [])
    other = runtime.runtime.modules[-1]
    for source in ("def message(): return 'two'", "raise RuntimeError('broken')",
                   None, "def message(): return 'new'"):
        if source is None:
            helper.unlink()
        else:
            helper.write_text(source, encoding="utf-8")
        for _ in range(2):
            now[0] += 0.1
            press(runtime, feed)
    assert context.logs == ["one", "two", "two", "two", "two", "two", "two", "new"]
    assert runtime.runtime.modules[-1] is other
    assert runtime.info()["modules"] == 2


def test_helper_is_opt_in_and_cannot_use_parent_paths(tmp_path):
    path = write_module(tmp_path, "ok")
    helpers = path.parent / "helpers"
    helpers.mkdir()
    marker = tmp_path / "ran"
    source = f"open({str(marker)!r}, 'w').close()"
    (helpers / "unused.py").write_text(source, encoding="utf-8")
    (tmp_path / "outside.py").write_text(source, encoding="utf-8")
    (path.parent / "invalid.py").write_text(
        "load_helper('../../outside')\nHANDLERS = {}", encoding="utf-8")
    runtime, _, _, _ = make_runtime(tmp_path, lambda: 0.0, [])
    assert runtime.runtime.module_ids() == ["bp-hot"]
    assert not marker.exists()


def test_missing_helper_can_be_added_after_start(tmp_path):
    path = write_module(tmp_path, "unused")
    path.write_text("load_helper('rules')\nHANDLERS = {}", encoding="utf-8")
    now = [0.0]
    runtime, _, _, info = make_runtime(tmp_path, lambda: now[0], [])
    assert info["modules"] == 0
    (path.parent / "helpers").mkdir()
    (path.parent / "helpers" / "rules.py").write_text("score = 2", encoding="utf-8")
    for instant in (0.1, 0.2):
        now[0] = instant
        runtime.update()
    assert runtime.info()["modules"] == 1
    assert "rules" not in runtime.runtime.modules[0].namespace


def test_disabled_watch_keeps_original_helper(tmp_path):
    path = write_module(tmp_path, "unused")
    path.write_text("rules = load_helper('rules')\nHANDLERS = {}", encoding="utf-8")
    (path.parent / "helpers").mkdir()
    helper = path.parent / "helpers" / "rules.py"
    helper.write_text("score = 2", encoding="utf-8")
    now = [0.0]
    runtime, _, _, _ = make_runtime(tmp_path, lambda: now[0], [], watch_blueprints=False)
    helper.write_text("score = 3", encoding="utf-8")
    for instant in (0.1, 0.2):
        now[0] = instant
        runtime.update()
    assert runtime.runtime.modules[0].namespace["rules"].score == 2


def test_v2_graph_change_alone_triggers_reload(tmp_path, monkeypatch):
    path = write_module(tmp_path, "unused")
    path.write_text("# Generated by the Corona editor blueprint compiler (v2).\n", encoding="utf-8")
    graph = path.with_suffix(".json")

    def save(value):
        graph.write_text(json.dumps({"id": path.stem, "format": "corona.blueprint/1",
                                     "graph": {"value": value}}), encoding="utf-8")

    def compile_graph(graph, *args, **kwargs):
        return {"ok": True, "source": "HANDLERS = {}\nscore = " + str(graph["value"])}

    monkeypatch.setattr(game_runtime.blueprint_runtime.blueprint_codegen, "compile_graph", compile_graph)
    save(1)
    now = [0.0]
    runtime, _, _, _ = make_runtime(tmp_path, lambda: now[0], [])
    save(2)
    for instant in (0.1, 0.2):
        now[0] = instant
        runtime.update()
    assert runtime.runtime.modules[0].namespace["score"] == 2
