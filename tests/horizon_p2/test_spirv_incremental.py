"""Exercise real slangc depfiles and incremental builds in a disposable project."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


PROJECT = """\
cmake_minimum_required(VERSION 4.0)
project(SpirvDependencies LANGUAGES NONE)
include(build_tools/cmake/corona_spirv.cmake)
add_custom_target(shaders)
corona_compile_spirv(shaders NAME nested SOURCE nested.slang INCLUDE_DIRS "shared files"
    LANGUAGE slang STAGE compute ENTRY evaluate PROFILE spirv_1_5)
corona_compile_spirv(shaders NAME fixed SOURCE fixed.slang LAYOUT fixed.json
    LANGUAGE slang STAGE compute ENTRY evaluate PROFILE spirv_1_5)
"""


def exercise(root: Path, args: argparse.Namespace) -> None:
    # Copy only the build helper, grammar and CLI. The test can then replace its
    # compiler without changing the real Slang SDK or any checkout timestamps.
    repo = Path(__file__).resolve().parents[2]
    for path in ("build_tools/cmake/corona_spirv.cmake", "build_tools/spirv.py",
                 "third_party/spirv-headers/include/spirv/unified1/spirv.core.grammar.json"):
        (root / path).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(repo / path, root / path)
    (root / "build_tools/binary_dependencies.py").write_text(
        "def slang_root(repo): return repo / 'sdk'\n", encoding="utf-8")
    compiler = root / "sdk/bin" / args.compiler.name
    compiler.parent.mkdir(parents=True)
    shutil.copy2(args.compiler, compiler)
    env = os.environ.copy()
    search = {"win32": "PATH", "darwin": "DYLD_LIBRARY_PATH"}.get(sys.platform, "LD_LIBRARY_PATH")
    env[search] = os.pathsep.join([str(args.compiler.parent), str(args.compiler.parent.parent / "lib"),
                                   env.get(search, "")])

    (root / "CMakeLists.txt").write_text(PROJECT, encoding="utf-8")
    shared = root / "shared files"
    shared.mkdir()
    leaf = shared / "size.slang"
    leaf.write_text("#define WIDTH 4\n", encoding="utf-8")
    (shared / "outer.slang").write_text('#include "size.slang"\n', encoding="utf-8")
    kernel = '[shader("compute")] [numthreads(WIDTH,2,1)] void evaluate() {}\n'
    (root / "nested.slang").write_text('#include "outer.slang"\n' + kernel, encoding="utf-8")
    (root / "fixed.slang").write_text(kernel.replace("WIDTH", "8"), encoding="utf-8")
    layout = dict(stage="compute", entry="evaluate", profile="spirv_1_5", local_size=[8, 2, 1],
                  inputs={}, outputs={}, blocks={}, descriptors={}, capabilities=["Shader"], extensions=[])
    baseline = root / "fixed.json"
    baseline.write_text(json.dumps(layout), encoding="utf-8")
    build = root / "build"
    subprocess.run([args.cmake, "-S", root, "-B", build, "-G", "Ninja Multi-Config",
                    f"-DPython_EXECUTABLE={sys.executable}", f"-DCMAKE_MAKE_PROGRAM={args.ninja}"],
                   check=True, env=env)

    def compile_config(config="Release", expect_failure=False):
        command = [args.cmake, "--build", build, "--config", config, "--target", "shaders"]
        if expect_failure:
            result = subprocess.run(command, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            if result.returncode == 0 or b"SPIR-V layout mismatch" not in result.stdout:
                raise AssertionError(f"Expected layout mismatch, got {result.stdout!r}")
        else:
            subprocess.run(command, env=env, check=True)
        output = build / "spirv/shaders" / config / "corona_spirv"
        sizes = json.loads((output / "nested.json").read_text(encoding="utf-8"))["local_size"]
        return (sizes[0], (output / "nested.hpp").stat().st_mtime_ns,
                (output / "fixed.hpp").stat().st_mtime_ns)

    initial = compile_config()
    if initial[0] != 4 or compile_config() != initial:
        raise AssertionError("Unexpected rebuild with unchanged shaders")
    debug = compile_config("Debug")
    if debug[0] != 4 or compile_config() != initial:
        raise AssertionError("Debug and Release outputs are not isolated")

    leaf.write_text("#define WIDTH 7\n", encoding="utf-8")
    changed = compile_config()
    if changed[0] != 7 or changed[1] == initial[1] or changed[2] != initial[2]:
        raise AssertionError("Nested include did not rebuild exactly one shader")
    compiler.touch()
    rebuilt = compile_config()
    if rebuilt[1] == changed[1] or rebuilt[2] == changed[2]:
        raise AssertionError("Compiler replacement did not rebuild both shaders")

    layout["local_size"][0] = 9
    baseline.write_text(json.dumps(layout), encoding="utf-8")
    if compile_config(expect_failure=True) != rebuilt:
        raise AssertionError("A failed layout check replaced the last good header")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", required=True, type=Path)
    parser.add_argument("--cmake", default="cmake")
    parser.add_argument("--ninja", default=shutil.which("ninja"))
    parser.add_argument("--temp", type=Path)
    options = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="spirv test ", dir=options.temp) as folder:
        exercise(Path(folder).resolve(), options)
