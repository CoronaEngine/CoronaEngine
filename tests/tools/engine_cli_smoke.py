"""Exercise a deployed host with no project, UI automation or source-tree imports."""

import argparse
import json
import subprocess
import tempfile
from pathlib import Path


def verify(executable: Path, editor: bool):
    def run(*args, expected=0):
        result = subprocess.run([str(executable), *args], cwd=executable.parent,
                                capture_output=True, timeout=120, encoding="utf-8", errors="replace")
        if result.returncode != expected:
            raise RuntimeError(f"{args}: expected {expected}, got {result.returncode}\n"
                               f"{result.stdout[-1500:]}\n{result.stderr[-1500:]}")
        print("PASS", *args)
        return result.stdout

    assert "--smoke-test" in run("--help")
    assert run("--version").startswith("CoronaEngine ")
    run("--frames", "0", expected=2)
    run("--frames", "2x", expected=2)
    run("--smoke-test", "--game", "absent", expected=2)
    assert "headless passed: ticks=2" in run("--headless", "--frames=2")
    assert "smoke-test passed: ticks=3" in run("--smoke-test", "--frames", "3")
    if not editor:
        return
    assert isinstance(json.loads(run("--mcp-status")), list)
    run("--mcp-port", "65536", expected=2)
    assert "--python-expr" in run("--help")
    run("--python-expr", "pass", "--frames", "5", expected=2)
    run("--python-expr", "pass", "--python-expr", "pass", expected=2)
    run("--python-expr", "import os; os.environ['CORONA_CLI_OK']='1'; raise ValueError()", expected=1)
    schema = json.loads(run("--api-schema"))
    assert "transform" in schema["types"]["Actor"]["properties"]
    assert "engine.create_scene" in schema["functions"]
    code = ("import CoronaEngine as ce; scene = ce.engine.create_scene('CLI'); "
            "print('CREATED', scene.name)")
    assert "CREATED CLI" in run("--python-expr", code)
    run("--python-expr", "raise RuntimeError('expected failure')", expected=1)
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp) / "引擎 test.py"
        path.write_text("import CoronaEngine as ce\nassert ce.engine.state().initialized\nprint('SCRIPT_OK')\n")
        assert "SCRIPT_OK" in run("--python", str(path))
    run("--python", str(path), expected=2)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("--editor", action="store_true", help="Also require schema and embedded Python")
    args = parser.parse_args()
    verify(args.executable.resolve(strict=True), args.editor)
