"""Windows integration check for the saved Conan configure/build environment."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from build_tools.scripts.msvc_showincludes import dependency_prefixes, normalize_line
from build_tools.workflow import build_dir, load_conan_build_environment


ROOT = Path(__file__).resolve().parents[2]


class ShowIncludesTests(unittest.TestCase):
    def test_localized_dependencies_survive_both_code_page_directions(self):
        prefix = "注意: 包含文件:  "
        path = "D:\\工程\\材质.h\r\n"
        for configure_encoding in ("utf-8", "cp936"):
            prefixes = dependency_prefixes(prefix.encode(configure_encoding), "cp936")
            for build_encoding in ("utf-8", "cp936"):
                with self.subTest(configure=configure_encoding, build=build_encoding):
                    line = (prefix + "  " + path).encode(build_encoding)
                    self.assertEqual(normalize_line(line, prefixes),
                                     b"Note: including file: " + path.encode("utf-8"))

    def test_english_dependency_and_diagnostic_output(self):
        prefixes = dependency_prefixes(b"Note: including file: ", "cp936")
        self.assertEqual(normalize_line(b"Note: including file:   D:\\header.h\r\n", prefixes),
                         b"Note: including file: D:\\header.h\r\n")
        diagnostic = "源文件.cpp(1): error C2065: identifier\r\n".encode("cp936")
        self.assertEqual(normalize_line(diagnostic, prefixes), diagnostic)

    def test_english_prefix_with_legacy_non_ascii_path(self):
        prefixes = dependency_prefixes(b"Note: including file: ", "cp936")
        path = "D:\\工程\\材质.h\r\n"
        self.assertEqual(
            normalize_line(b"Note: including file: " + path.encode("cp936"), prefixes),
            b"Note: including file: " + path.encode("utf-8"),
        )


@unittest.skipUnless(os.name == "nt", "requires the saved Windows Conan toolchain")
class MsvcBuildEnvironmentTests(unittest.TestCase):
    def test_header_edit_rebuilds_with_saved_conan_environment(self):
        cache = build_dir(ROOT, "RelWithDebInfo", "examples") / "CMakeCache.txt"
        if not cache.exists():
            self.skipTest("requires the configured examples-relwithdebinfo preset")
        environment = load_conan_build_environment(ROOT, "RelWithDebInfo", "examples")
        values = {}
        for line in cache.read_text(encoding="utf-8").splitlines():
            if "=" in line and not line.startswith(("#", "//")):
                key, value = line.split("=", 1)
                values[key.split(":", 1)[0]] = value

        def run(*command, env=environment):
            result = subprocess.run(
                command, cwd=ROOT, env=env,
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120,
            )
            self.assertEqual(result.returncode, 0, result.stdout.decode("utf-8", errors="replace"))
            return result

        with tempfile.TemporaryDirectory(prefix="corona-msvc-", dir=ROOT / "build") as directory:
            source = Path(directory)
            build = source / "build"
            (source / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.29)\n"
                "project(HeaderDependencyProbe LANGUAGES CXX)\n"
                f'set(Python_EXECUTABLE "{Path(sys.executable).as_posix()}")\n'
                f'include("{ROOT.as_posix()}/build_tools/cmake/corona_msvc_dependencies.cmake")\n'
                "add_executable(probe main.cpp)\n"
                "target_compile_options(probe PRIVATE /utf-8)\n",
                encoding="utf-8",
            )
            (source / "main.cpp").write_text(
                '#include <cstdlib>\n#include "工程/value.h"\nint main() { return PROBE_VALUE; }\n',
                encoding="utf-8",
            )
            (source / "工程").mkdir()
            header = source / "工程/value.h"
            header.write_text("#define PROBE_VALUE 0\n", encoding="ascii")
            cmake = values["CMAKE_COMMAND"]
            run(cmake, "-S", str(source), "-B", str(build), "-G", "Ninja",
                "-DCMAKE_MAKE_PROGRAM=" + values["CMAKE_MAKE_PROGRAM"])
            # IDE build processes need not inherit the configure process's toolchain.
            build_env = {k: v for k, v in environment.items()
                         if k.upper() not in {"INCLUDE", "LIB", "LIBPATH"}}
            run(cmake, "--build", str(build), env=build_env)
            executable = str(build / "probe.exe")
            run(executable)
            # A second build is a no-op; then editing only the Unicode header
            # must invalidate the object through the relocated launcher.
            self.assertIn(b"no work to do", run(cmake, "--build", str(build)).stdout)
            header.write_text("#define PROBE_VALUE 7\n", encoding="ascii")
            run(cmake, "--build", str(build))
            self.assertEqual(subprocess.run([executable], env=environment, timeout=10).returncode, 7)



# Retain the original CLion/code-page regression for developers with that profile.
@unittest.skipUnless(os.name == "nt", "requires the saved Windows CLion toolchain")
class ClionMsvcEncodingTests(unittest.TestCase):
    def test_environment_import_preserves_empty_git_config_value(self):
        cache = ROOT / "cmake-build-relwithdebinfo/CMakeCache.txt"
        if not cache.exists():
            self.skipTest("requires the configured CLion profile")
        cmake = next(line.split("=", 1)[1] for line in
                     cache.read_text(encoding="utf-8").splitlines()
                     if line.startswith("CMAKE_COMMAND:INTERNAL="))

        def quote(value):
            return "'" + str(value).replace("'", "''") + "'"

        temporary_root = ROOT / ".workspace/tmp/clion-msvc-environment"
        temporary_root.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=temporary_root) as directory:
            script = Path(directory) / "check.ps1"
            helper = ROOT / ".agents/skills/clion-cmake-relwithdebinfo/scripts/clion-msvc.ps1"
            script.write_text(
                "$ErrorActionPreference = 'Stop'\n"
                f". {quote(helper)}\n"
                f"Import-ClionMsvcEnvironment -RepositoryRoot {quote(ROOT)} "
                f"-CMakePath {quote(cmake)}\n"
                f"& git -C {quote(ROOT)} config --get corona.environmentProbe\n"
                "exit $LASTEXITCODE\n",
                encoding="utf-8-sig",
            )
            environment = {key: value for key, value in os.environ.items()
                           if not key.upper().startswith("GIT_CONFIG")}
            environment.update(GIT_CONFIG_COUNT="1",
                               GIT_CONFIG_KEY_0="corona.environmentProbe",
                               GIT_CONFIG_VALUE_0="")
            result = subprocess.run(
                ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script)],
                env=environment, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30,
            )
            self.assertEqual(result.returncode, 0, result.stdout.decode("utf-8", errors="replace"))

    def test_header_edit_rebuilds_after_legacy_console_start(self):
        cache = ROOT / "cmake-build-relwithdebinfo/CMakeCache.txt"
        if not cache.exists():
            self.skipTest("requires the configured CLion profile")
        values = {}
        for line in cache.read_text(encoding="utf-8").splitlines():
            if "=" in line and not line.startswith(("#", "//")):
                key, value = line.split("=", 1)
                values[key.split(":", 1)[0]] = value

        def quote(value):
            return "'" + str(value).replace("'", "''") + "'"

        with tempfile.TemporaryDirectory(prefix="corona-msvc-工程 ") as directory:
            source = Path(directory)
            (source / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.29)\n"
                "project(HeaderDependencyProbe LANGUAGES CXX)\n"
                f'set(Python_EXECUTABLE "{Path(sys.executable).as_posix()}")\n'
                f'include("{ROOT.as_posix()}/build_tools/cmake/corona_msvc_dependencies.cmake")\n'
                "add_executable(probe main.cpp)\n",
                encoding="utf-8",
            )
            (source / "main.cpp").write_text(
                '#include "value.h"\nint main() { return PROBE_VALUE; }\n',
                encoding="ascii",
            )
            (source / "value.h").write_text("#define PROBE_VALUE 0\n", encoding="ascii")
            helper = ROOT / ".agents/skills/clion-cmake-relwithdebinfo/scripts/clion-msvc.ps1"
            script = source / "check.ps1"
            script.write_text(
                "$ErrorActionPreference = 'Stop'\n"
                "[Console]::OutputEncoding = [Text.Encoding]::GetEncoding(936)\n"
                f". {quote(helper)}\n"
                f"Import-ClionMsvcEnvironment -RepositoryRoot {quote(ROOT)} "
                f"-CMakePath {quote(values['CMAKE_COMMAND'])}\n"
                f"& {quote(values['CMAKE_COMMAND'])} -S {quote(source)} "
                f"-B {quote(source / 'build')} -G Ninja "
                f"{quote('-DCMAKE_MAKE_PROGRAM=' + values['CMAKE_MAKE_PROGRAM'])}\n"
                "if ($LASTEXITCODE) { exit $LASTEXITCODE }\n"
                "[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)\n"
                f"& {quote(values['CMAKE_COMMAND'])} --build {quote(source / 'build')}\n"
                "if ($LASTEXITCODE) { exit $LASTEXITCODE }\n"
                f"& {quote(source / 'build/probe.exe')}\n"
                "if ($LASTEXITCODE -ne 0) { throw 'initial compile failed' }\n"
                f"Set-Content -Encoding ascii -LiteralPath {quote(source / 'value.h')} "
                "-Value '#define PROBE_VALUE 7'\n"
                f"& {quote(values['CMAKE_COMMAND'])} --build {quote(source / 'build')}\n"
                "if ($LASTEXITCODE) { exit $LASTEXITCODE }\n"
                f"& {quote(source / 'build/probe.exe')}\n"
                "if ($LASTEXITCODE -ne 7) { throw 'header change did not rebuild the executable' }\n"
                "exit 0\n",
                encoding="utf-8-sig",
            )
            result = subprocess.run(
                ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120,
            )
            rules = source / "build/CMakeFiles/rules.ninja"
            prefix = ([line for line in rules.read_bytes().splitlines()
                       if line.startswith(b"msvc_deps_prefix")] if rules.exists() else [])
            self.assertEqual(result.returncode, 0,
                             repr(prefix) + "\n" + result.stdout.decode("utf-8", errors="replace"))


if __name__ == "__main__":
    unittest.main()
