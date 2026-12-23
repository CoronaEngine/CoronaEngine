"""Exercise installed Ocarina IR generation and Corona's ownership and SDK checks."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


PROJECT = """\
cmake_minimum_required(VERSION 4.0)
project(LibraryDependencies LANGUAGES NONE)
add_executable(Horizon::ocarina_shader_header IMPORTED)
set_property(TARGET Horizon::ocarina_shader_header PROPERTY IMPORTED_LOCATION "${GENERATOR_EXE}")
include("${Horizon_DIR}/OcarinaShaderLibrary.cmake")
include("${CORONA_MODULE}")

add_library(primary OBJECT EXCLUDE_FROM_ALL)
add_library(control OBJECT EXCLUDE_FROM_ALL)
set_target_properties(primary control PROPERTIES LINKER_LANGUAGE CXX)
corona_shader_library(primary FILE shaders/channel.slang ALIAS corona_channel)
corona_shader_library(control FILE shaders/control.slang ALIAS corona_control)
get_target_property(first primary OCARINA_SHADER_LIBRARY_HEADERS)
get_target_property(second control OCARINA_SHADER_LIBRARY_HEADERS)
add_custom_target(proxies DEPENDS "${first}" "${second}")
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/headers.txt" CONTENT "${first}\\n${second}\\n")

if(DUPLICATE)
    add_library(conflict OBJECT EXCLUDE_FROM_ALL)
    if(DUPLICATE STREQUAL "alias")
        corona_shader_library(conflict FILE shaders/third.slang ALIAS corona_channel)
    elseif(DUPLICATE STREQUAL "source")
        corona_shader_library(conflict FILE shaders/detail/../channel.slang ALIAS corona_third)
    elseif(DUPLICATE STREQUAL "case")
        corona_shader_library(conflict FILE shaders/CHANNEL.slang ALIAS corona_third)
    endif()
endif()
"""


def exercise(root: Path, args: argparse.Namespace) -> None:
    fixtures = Path(__file__).resolve().parent
    module = fixtures.parents[1] / "build_tools/cmake/corona_shader_library.cmake"
    shaders = root / "shaders"
    shutil.copytree(fixtures / "shaders", shaders)
    leaf = shaders / "detail/channel_bits.slang"
    for name in ("control", "third"):
        (shaders / f"{name}.slang").write_text(
            "uint passThrough(uint x) { return x; }\n", encoding="utf-8")

    package = root / "sdk/prefix/lib/cmake/Horizon"
    package.mkdir(parents=True)
    for name in ("OcarinaShaderLibrary.cmake", "HorizonConfig.cmake"):
        shutil.copy2(args.horizon_dir / name, package / name)
    stamp = root / "sdk/stamp.json"
    original = '{"source":{"head":"sdk-a"}}\n'
    stamp.write_text(original, encoding="utf-8")
    (root / "CMakeLists.txt").write_text(PROJECT, encoding="utf-8")

    generator = args.generator_exe.resolve(strict=True)
    env = os.environ.copy()
    search = {"win32": "PATH", "darwin": "DYLD_LIBRARY_PATH"}.get(sys.platform, "LD_LIBRARY_PATH")
    env[search] = os.pathsep.join(filter(None, (str(generator.parent), str(generator.parent.parent / "lib"),
                                               env.get(search))))

    def run(*command, reject=False):
        result = subprocess.run(command, cwd=root, env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, errors="replace")
        if reject:
            if not result.returncode or "already owned by primary" not in " ".join(result.stdout.split()):
                raise AssertionError(f"Expected duplicate ownership rejection: {result.stdout}")
        elif result.returncode:
            raise RuntimeError(f"{command} failed:\n{result.stdout}")
        return result.stdout

    def configure(build, conflict=""):
        run(args.cmake, "-S", root, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_MAKE_PROGRAM={args.ninja}", f"-DHorizon_DIR={package.as_posix()}",
            f"-DGENERATOR_EXE={generator.as_posix()}", f"-DCORONA_MODULE={module.as_posix()}",
            f"-DDUPLICATE={conflict}", reject=bool(conflict))

    build = root / "build"
    configure(build)
    headers = [Path(line) for line in (build / "headers.txt").read_text(encoding="utf-8").splitlines()]
    fingerprint = build / "ocarina_shader_library/sdk.txt"

    def compile_proxies(expected):
        output = run(args.cmake, "--build", build, "--target", "proxies", "--verbose", "--parallel", "2")
        if output.count("--include-name") != expected:
            raise AssertionError(f"Expected {expected} generator invocations:\n{output}")
        state = []
        for header in headers:
            source = header.with_suffix(".cpp")
            # A change to just the generator's build tag is insufficient.
            ir = source.read_bytes().partition(b"ir[] = {")[2].partition(b"};")[0].strip()
            if not header.stat().st_size or not ir:
                raise AssertionError(f"Missing generated proxy or embedded IR in {source}")
            state.append((header.stat().st_mtime_ns, source.stat().st_mtime_ns, ir))
        return state

    first, control = compile_proxies(2)
    initial_identity = fingerprint.read_bytes()
    if compile_proxies(0) != [first, control]:
        raise AssertionError("Unchanged inputs rewrote generated files")

    # channel.slang -> limits.slang -> detail/channel_bits.slang.
    leaf.write_text("#define CORONA_CHANNEL_BITS 7\n", encoding="utf-8")
    changed, stable = compile_proxies(1)
    if changed[2] == first[2] or stable != control:
        raise AssertionError("Nested include did not change only the dependent IR")
    if compile_proxies(0) != [changed, stable]:
        raise AssertionError("Nested include rebuild did not converge")

    stamp.write_text('{"source":{"head":"sdk-b"}}\n', encoding="utf-8")
    compile_proxies(2)
    if fingerprint.read_bytes() == initial_identity:
        raise AssertionError("SDK stamp was not tracked by CMake")
    compile_proxies(0)

    # A package rollback may restore an older timestamp. Reconfiguring must
    # still change the content fingerprint without touching the host tool.
    stamp.write_text(original, encoding="utf-8")
    old = stamp.stat().st_mtime - 3600
    os.utime(stamp, (old, old))
    configure(build)
    compile_proxies(2)
    if fingerprint.read_bytes() != initial_identity:
        raise AssertionError("Restoring the original SDK did not restore its identity")
    configure(build)
    compile_proxies(0)

    for conflict in ("source", "alias"):
        configure(root / f"duplicate-{conflict}", conflict)
    if sys.platform == "win32":
        configure(root / "duplicate-case", "case")
    print("PASS: nested library IR, unchanged builds, SDK replacement and rollback, duplicate source and alias")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cmake", default="cmake")
    parser.add_argument("--ninja", default=shutil.which("ninja"))
    parser.add_argument("--generator-exe", required=True, type=Path)
    parser.add_argument("--horizon-dir", required=True, type=Path)
    parser.add_argument("--temp", type=Path)
    options = parser.parse_args()
    if not options.ninja:
        parser.error("Pass --ninja or put Ninja on PATH")
    with tempfile.TemporaryDirectory(prefix="ocarina lib ", dir=options.temp) as tmp:
        exercise(Path(tmp).resolve(), options)
