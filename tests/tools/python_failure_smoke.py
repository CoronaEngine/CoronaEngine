"""Exercise Python bootstrap and worker failures in an isolated Windows editor build."""
import argparse
import ctypes
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time


def close_editor_window(pid: int) -> bool:
    """Send WM_CLOSE only to the SDL window of our test process."""
    user = ctypes.windll.user32
    sent = False

    @ctypes.WINFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p)
    def visit(window, unused):
        nonlocal sent
        owner = ctypes.c_uint32()
        hwnd = ctypes.c_void_p(window)
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid:
            name = ctypes.create_unicode_buffer(128)
            user.GetClassNameW(hwnd, name, len(name))
            if "SDL" in name.value and user.IsWindowVisible(hwnd):
                sent = bool(user.PostMessageW(hwnd, 0x0010, 0, 0))
        return not sent

    user.EnumWindows(visit, 0)
    return sent


def verify(engine: Path, work: Path):
    root = engine.parent
    plugin = (root / "plugins/python/corona_python_plugin.dll").resolve(strict=True)
    for path in root.iterdir():
        if (path.is_file() and (path == engine or path.suffix.lower() == ".dll")
                and not path.name.lower().startswith(("libcef", "chrome", "python"))):
            try:
                os.link(path, work / path.name)
            except OSError:
                shutil.copyfile(path, work / path.name)
    for folder in ("assets", "slang"):
        shutil.copytree(root / folder, work / folder)
    def configure(**overrides):
        config = {"name": "python", "path": str(plugin), **overrides}
        (work / "CoronaEngine.json").write_text(json.dumps({"plugins": [config]}), encoding="utf-8")

    configure()
    entry = work / "CabbageEditor/main.py"
    entry.parent.mkdir()
    game = work / "game"
    game.mkdir()
    (game / "project.json").write_text("{}", encoding="utf-8")
    env = dict(os.environ, CORONA_REQUIRE_PACKAGED_PYTHON="1", CORONA_GAME_USER_DIR=str(work / "user"))
    env.pop("CORONA_GAME_PROJECT", None)

    def check(name, script, marker, *, mode="cli", expected=1, error=None, timeout_case=False):
        shutil.rmtree(entry.parent / "__pycache__", ignore_errors=True)
        entry.write_text(script, encoding="utf-8")
        args = {"cli": ["--python-expr", "pass"], "game": ["--game", str(game)], "editor": []}
        log = work / f"{name}.log"
        with log.open("wb") as stream:
            process = subprocess.Popen([work / engine.name, *args[mode]], cwd=work, env=env,
                                       stdout=stream, stderr=stream)
            try:
                if mode == "editor" and expected == 0:
                    # Keep the owner thread pumping after the plugin degrades.
                    deadline = time.monotonic() + 45
                    while process.poll() is None and time.monotonic() < deadline:
                        if marker.encode() in log.read_bytes() and close_editor_window(process.pid):
                            break
                        time.sleep(.1)
                    else:
                        raise AssertionError(f"{name}: no live editor window\n{log.read_bytes()[-1600:]!r}")
                process.wait(timeout=45)
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait()
        text = log.read_text(encoding="utf-8", errors="replace")
        bad = ("SIGSEGV", "EXCEPTION_ACCESS_VIOLATION", "RUN_MUST_NOT_EXECUTE",
               "survived cooperative shutdown")
        if timeout_case:
            if ("python.lifecycle.shutdown_timeout" not in text or "execution_phase=" not in text
                    or "Engine shutdown complete" in text):
                raise AssertionError(f"{name}: missing shutdown diagnostics\n{text[-2200:]}")
        else:
            bad += ("shutdown_timeout",)
        if "Failed to initialize engine" in text and (
                text.count("GeometrySystem: Shutting down") != 1 or "WindowSystem: Shutting down" in text):
            raise AssertionError(f"{name}: incomplete rollback\n{text[-2200:]}")
        if error and ("[Python Error] Traceback" not in text or f"RuntimeError: {error}" not in text):
            raise AssertionError(f"{name}: missing traceback for {error}\n{text[-2500:]}")
        if (process.returncode != expected or marker not in text or any(tag in text for tag in bad)
                or ("runtime failure:" in text and "Engine shutdown complete" not in text)):
            raise AssertionError(f"{name}: exit {process.returncode}\n{text[-2500:]}")
        print(f"PASS {name}", flush=True)

    check("bad-run", "run = 42\ndef loop(): pass\n", "main.run is not callable")
    check("bad-loop", "def run(): print('RUN_MUST_NOT_EXECUTE', flush=True)\nloop = None\n",
          "main.loop is not callable")
    check("missing-loop", "def run(): pass\n", "python_entry_resolution")
    check("run-error", "def run(): raise RuntimeError('bootstrap failed')\ndef loop(): pass\n",
          "Failed to initialize engine", error="bootstrap failed")
    check("game-init-rollback", "def run(): raise RuntimeError('cancel game')\ndef loop(): pass\n",
          "AcousticsSystem: Shutdown complete", mode="game", error="cancel game")
    crash = "def run(): pass\ndef loop(): raise RuntimeError('worker failed')\n"
    check("loop-error", crash, "runtime failure:", error="worker failed")
    check("early-return", "def run(): pass\ndef loop(): return {}\n",
          "runtime failure: main.loop returned without a stop request")
    check("game-loop-error", crash, "runtime failure:", mode="game")
    check("editor-loop-error", crash, "Editor remains open without scripting", mode="editor", expected=0)

    configure(required=True)
    check("mandatory-editor-worker", crash, "runtime failure:", mode="editor", error="worker failed")
    configure(required=False)
    check("optional-editor-init", "def run(): raise RuntimeError('optional boot')\ndef loop(): pass\n",
          "Editor remains open without scripting", mode="editor", expected=0, error="optional boot")
    check("optional-cli-worker", crash, "runtime failure:", error="worker failed")
    configure(required=False, dependencies=["absent"])
    check("blocked-editor-script", crash, "unavailable: missing dependency absent", mode="editor", expected=0)
    check("blocked-cli-script", crash, "this option requires a script provider")
    configure()

    stop = """import os, time, CoronaEngine as ce
def run(): pass
def loop():
    while not ce.engine.state().initialized: time.sleep(.005)
    ce._context.script_succeeded()
    ce.engine.exit()
    while not ce._context.should_stop(): time.sleep(.005)
"""
    check("shutdown-error", stop + "    raise RuntimeError('late failure')\n", "runtime failure:")
    check("cooperative-stop", stop + "    return {}\n", "Engine shutdown complete", expected=0)

    # Hold the GIL well past the deadline. The native owner must collect
    # diagnostics and terminate the isolated child without calling Python.
    check("wedged-loop", stop + "    import ctypes\n    ctypes.PyDLL('kernel32').Sleep(30000)\n",
          "[PluginHost] System Script did not stop within 3 seconds", timeout_case=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("engine", type=Path)
    parser.add_argument("--skip-if-unbuilt", action="store_true")
    args = parser.parse_args()
    if args.skip_if_unbuilt and not args.engine.is_file():
        print("Build the editor executable to run PythonFailureSmoke")
        raise SystemExit(77)
    if os.name != "nt":
        parser.error("This test uses the Windows plugin loader and window API")
    scratch = Path(__file__).resolve().parents[2] / "build"
    scratch.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="python-failure-", dir=scratch) as temp:
        verify(args.engine.resolve(strict=True), Path(temp))
