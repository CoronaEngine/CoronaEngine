"""Blueprint hot reload: replace changed modules without replaying the whole game."""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "embedded_python"))

import blueprint_runtime  # noqa: E402


class FakeContext:
    def __init__(self):
        self.logs = []

    def log(self, text):
        self.logs.append(text)

    def wait(self, seconds):
        yield float(seconds)


def write_module(directory, blueprint_id, body):
    path = Path(directory) / f"{blueprint_id}.py"
    path.write_text(
        "__blueprint_id__ = %r\n"
        "__blueprint_name__ = 'test'\n"
        "def run(ctx):\n%s\n"
        "HANDLERS = {'start': [run]}\n" % (blueprint_id, body),
        encoding="utf-8",
    )
    return path


def test_changed_module_is_reloaded_without_running_start_again(tmp_path):
    write_module(tmp_path, "bp-a", "    ctx.log('v1')")
    ctx = FakeContext()
    runtime = blueprint_runtime.BlueprintRuntime(ctx)
    runtime.load(tmp_path)
    runtime.start()
    assert ctx.logs == ["v1"]

    write_module(tmp_path, "bp-a", "    ctx.log('v2')")
    assert runtime.reload_changed() == 1

    assert ctx.logs == ["v1"]
    runtime.start()
    assert ctx.logs == ["v1", "v2"]


def test_unchanged_module_keeps_its_identity(tmp_path):
    write_module(tmp_path, "bp-a", "    ctx.log('a')")
    write_module(tmp_path, "bp-b", "    ctx.log('b')")
    ctx = FakeContext()
    runtime = blueprint_runtime.BlueprintRuntime(ctx)
    runtime.load(tmp_path)
    before = {module.blueprint_id: module for module in runtime.modules}

    write_module(tmp_path, "bp-a", "    ctx.log('a2')")
    runtime.reload_changed()

    after = {module.blueprint_id: module for module in runtime.modules}
    assert after["bp-b"] is before["bp-b"]
    assert after["bp-a"] is not before["bp-a"]


def test_changed_module_cancels_its_waiting_generator(tmp_path):
    write_module(tmp_path, "bp-a",
                 "    yield from ctx.wait(1.0)\n    ctx.log('late')")
    ctx = FakeContext()
    runtime = blueprint_runtime.BlueprintRuntime(ctx)
    runtime.load(tmp_path)
    runtime.start()
    assert runtime._active

    write_module(tmp_path, "bp-a", "    ctx.log('fresh')")
    runtime.reload_changed()

    assert runtime._active == []
    runtime.tick(2.0)
    assert ctx.logs == []


def test_removed_module_is_dropped(tmp_path):
    write_module(tmp_path, "bp-a", "    ctx.log('a')")
    write_module(tmp_path, "bp-b", "    ctx.log('b')")
    runtime = blueprint_runtime.BlueprintRuntime(FakeContext())
    runtime.load(tmp_path)

    (tmp_path / "bp-a.py").unlink()
    assert runtime.reload_changed() == 1
    assert runtime.module_ids() == ["bp-b"]


def test_invalid_replacement_keeps_the_previous_module(tmp_path):
    write_module(tmp_path, "bp-a", "    ctx.log('good')")
    ctx = FakeContext()
    runtime = blueprint_runtime.BlueprintRuntime(ctx)
    runtime.load(tmp_path)

    (tmp_path / "bp-a.py").write_text("def broken(:\n", encoding="utf-8")
    assert runtime.reload_changed() == 0
    assert runtime.module_ids() == ["bp-a"]
    runtime.start()
    assert ctx.logs == ["good"]

    write_module(tmp_path, "bp-a", "    ctx.log('fixed')")
    runtime.reload_changed()
    runtime.start()
    assert ctx.logs == ["good", "fixed"]


def test_new_module_is_picked_up(tmp_path):
    write_module(tmp_path, "bp-a", "    ctx.log('a')")
    runtime = blueprint_runtime.BlueprintRuntime(FakeContext())
    runtime.load(tmp_path)

    write_module(tmp_path, "bp-b", "    ctx.log('b')")
    assert runtime.reload_changed() == 1
    assert runtime.module_ids() == ["bp-a", "bp-b"]
