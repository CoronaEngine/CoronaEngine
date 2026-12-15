"""Real Git + CMake + Ninja regeneration for source submodules, without package-manager installs."""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from build_tools.paths import REPO_ROOT
from build_tools.workflow import safe_remove


GIT_CONFIG = (
    "-c", "user.name=CoronaEngine Tests",
    "-c", "user.email=tests@example.invalid",
    "-c", "commit.gpgsign=false",
)
CMAKE = shutil.which("cmake")
NINJA = shutil.which("ninja")


def git(cwd: Path, *arguments: str) -> str:
    result = subprocess.run(
        ("git", *GIT_CONFIG, "-C", str(cwd), *arguments),
        text=True,
        capture_output=True,
        check=False,
    )
    if result.returncode != 0:
        raise AssertionError(f"git {' '.join(arguments)} failed: {result.stderr.strip()}")
    return result.stdout.strip()


@unittest.skipUnless(CMAKE and NINJA, "requires existing CMake and Ninja; no tool installation")
class CMakeSubmoduleRegenerationTests(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory(prefix="corona-cmake-workspaces-")
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name).resolve()

        transport = mock.patch.dict(
            os.environ, {"GIT_ALLOW_PROTOCOL": "file", "GIT_TERMINAL_PROMPT": "0"}
        )
        transport.start()
        self.addCleanup(transport.stop)

        # A dependency remote with a meaningful history: a depth-1 clone must not
        # contain the older commit, so the fixture can verify shallow preparation.
        self.seed = root / "dependency seed"
        self.seed.mkdir()
        git(self.seed, "init", "-b", "main")
        (self.seed / "value.txt").write_text("old\n", encoding="utf-8")
        git(self.seed, "add", "value.txt")
        git(self.seed, "commit", "-m", "old")
        self.old = git(self.seed, "rev-parse", "HEAD")
        (self.seed / "value.txt").write_text("new\n", encoding="utf-8")
        git(self.seed, "commit", "-am", "new")
        self.new = git(self.seed, "rev-parse", "HEAD")

        self.origin = root / "origin.git"
        git(root, "init", "--bare", "--initial-branch=main", self.origin.as_posix())
        self.origin_uri = self.origin.as_uri()
        git(self.seed, "remote", "add", "origin", self.origin_uri)
        git(self.seed, "push", "origin", f"{self.old}:refs/heads/main")

        self.source = root / "engine with spaces"
        self.source.mkdir()
        git(self.source, "init", "-b", "main")
        (self.source / "README.md").write_text("engine\n", encoding="utf-8")
        git(self.source, "add", "README.md")
        git(self.source, "commit", "-m", "engine")
        for name in ("Horizon", "CoronaEditor"):
            git(
                self.source, "-c", "protocol.file.allow=always",
                "submodule", "add", self.origin_uri, name,
            )
            git(self.source, "config", "-f", ".gitmodules", f"submodule.{name}.shallow", "true")
        git(self.source, "add", ".gitmodules", "Horizon", "CoronaEditor")
        git(self.source, "commit", "-m", "add source submodules")
        for name in ("Horizon", "CoronaEditor"):
            self.assertEqual(git(self.source / name, "rev-parse", "HEAD"), self.old)

        build = root / "build with spaces"
        self.build = build
        (self.source / "prepare.py").write_text(
            "from pathlib import Path\nimport sys\n"
            f"sys.path.insert(0, {str(REPO_ROOT)!r})\n"
            "from build_tools import dev\n"
            "dev.ensure_submodules(Path(__file__).parent)\n",
            encoding="utf-8",
        )
        module = (REPO_ROOT / "build_tools/cmake/corona_dev_bootstrap.cmake").as_posix()
        (self.source / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 4.0)\n"
            f'include("{module}")\n'
            "set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS\n"
            '    "${CMAKE_SOURCE_DIR}/.gitmodules"\n'
            '    "${CMAKE_SOURCE_DIR}/prepare.py")\n'
            # Use the real submodule preparation and watcher, excluding unrelated
            # compiler/dependency provisioning from this offline fixture.
            f'execute_process(COMMAND "{Path(sys.executable).as_posix()}" -B\n'
            '    "${CMAKE_SOURCE_DIR}/prepare.py" COMMAND_ERROR_IS_FATAL ANY)\n'
            'corona_watch_source_workspace("${CMAKE_SOURCE_DIR}")\n'
            "foreach(name IN ITEMS Horizon CoronaEditor)\n"
            '    corona_watch_source_workspace("${CMAKE_SOURCE_DIR}/${name}")\n'
            '    execute_process(COMMAND git -C "${CMAKE_SOURCE_DIR}/${name}" rev-parse HEAD\n'
            "        OUTPUT_VARIABLE ${name}_head OUTPUT_STRIP_TRAILING_WHITESPACE\n"
            "        COMMAND_ERROR_IS_FATAL ANY)\n"
            "endforeach()\n"
            "project(WorkspaceRegeneration LANGUAGES NONE)\n"
            'set(heads "${Horizon_head} ${CoronaEditor_head}")\n'
            'file(APPEND "${CMAKE_BINARY_DIR}/configures.log" "${heads}\\n")\n'
            'file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/configured.txt" CONTENT "${heads}")\n'
            'add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/built.txt"\n'
            '    COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_BINARY_DIR}/configured.txt"\n'
            '            "${CMAKE_BINARY_DIR}/built.txt"\n'
            '    DEPENDS "${CMAKE_BINARY_DIR}/configured.txt" VERBATIM)\n'
            'add_custom_target(consumer ALL DEPENDS "${CMAKE_BINARY_DIR}/built.txt")\n',
            encoding="utf-8",
        )

    def run_cmake(self, *args, success: bool = True) -> str:
        result = subprocess.run(
            [CMAKE, *map(str, args)], capture_output=True, text=True, timeout=120,
        )
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode == 0, success, output)
        return output

    def compile(self, *, named: bool = True, success: bool = True) -> str:
        args = ["--build", str(self.build), "--config", "Release"]
        if named:
            args += ["--target", "consumer"]
        return self.run_cmake(*args, success=success)

    def pin(self, horizon: str, editor: str) -> None:
        for name, commit in (("Horizon", horizon), ("CoronaEditor", editor)):
            git(self.source, "update-index", "--cacheinfo", f"160000,{commit},{name}")
        git(self.source, "commit", "-m", "update source submodules")

    def push_new_dependency(self) -> None:
        git(self.seed, "push", "origin", "main")

    def assert_noop(self) -> None:
        product = self.build / "built.txt"
        before = product.stat().st_mtime_ns
        configurations = (self.build / "configures.log").read_text(encoding="utf-8")
        self.compile(named=False)
        self.assertEqual(product.stat().st_mtime_ns, before)
        self.assertEqual((self.build / "configures.log").read_text(encoding="utf-8"), configurations)

    def test_build_tracks_gitlinks_refs_and_deleted_checkouts(self) -> None:
        self.run_cmake(
            "-S", self.source, "-B", self.build, "-G", "Ninja Multi-Config",
            f"-DCMAKE_MAKE_PROGRAM={NINJA}",
        )
        horizon = self.source / "Horizon"
        editor = self.source / "CoronaEditor"
        for worktree in (horizon, editor):
            self.assertEqual(git(worktree, "rev-parse", "HEAD"), self.old)
        self.compile()
        self.assertEqual((self.build / "built.txt").read_text(), f"{self.old} {self.old}")
        self.assert_noop()

        # Updating the superproject gitlinks and pushing the dependency must make
        # the next build reconfigure and update both submodules to the new commits.
        self.push_new_dependency()
        self.pin(self.new, self.new)
        self.assertIn("Re-running CMake", self.compile(named=False))
        self.assertEqual((self.build / "built.txt").read_text(), f"{self.new} {self.new}")
        self.assert_noop()

        # Detached HEAD and a different symbolic branch must both be followed.
        git(horizon, "checkout", "--detach", self.old)
        self.compile()
        self.assertEqual(git(horizon, "rev-parse", "HEAD"), self.new)
        git(editor, "checkout", "-b", "developer")
        self.compile()
        git(editor, "reset", "--hard", self.old)
        self.compile()
        self.assertEqual(git(editor, "rev-parse", "HEAD"), self.new)

        # Packing removes loose refs; a later reset recreates one without changing HEAD.
        git(editor, "pack-refs", "--all", "--prune")
        self.compile()
        git(editor, "reset", "--hard", self.old)
        self.compile()
        self.assertEqual(git(editor, "rev-parse", "HEAD"), self.new)
        self.assert_noop()

        safe_remove(self.source, horizon)
        self.compile()
        self.assertEqual(git(horizon, "rev-parse", "HEAD"), self.new)
        self.assert_noop()

        # An unavailable gitlink must stop regeneration before anything is built.
        product_time = (self.build / "built.txt").stat().st_mtime_ns
        self.pin("b" * 40, self.new)
        self.compile(success=False)
        self.assertEqual((self.build / "built.txt").stat().st_mtime_ns, product_time)
        self.assertEqual(git(horizon, "rev-parse", "HEAD"), self.new)

        # Nonconflicting untracked files survive switching to another gitlink.
        self.pin(self.new, self.new)
        self.compile()
        (horizon / "notes.txt").write_text("local notes", encoding="utf-8")
        self.pin(self.old, self.new)
        (self.build / "built.txt").unlink()
        self.compile()
        self.assertEqual((horizon / "notes.txt").read_text(), "local notes")
        self.assertEqual(git(horizon, "rev-parse", "HEAD"), self.old)
        self.assertEqual((self.build / "built.txt").read_text(), f"{self.old} {self.new}")
        self.assert_noop()

        # A genuine conflict stops before compiling against the wrong version.
        product_time = (self.build / "built.txt").stat().st_mtime_ns
        (horizon / "value.txt").write_text("local edit\n", encoding="utf-8")
        self.pin(self.new, self.new)
        self.compile(success=False)
        self.assertEqual(git(horizon, "rev-parse", "HEAD"), self.old)
        self.assertEqual((horizon / "value.txt").read_text(), "local edit\n")
        self.assertEqual((self.build / "built.txt").stat().st_mtime_ns, product_time)
        # Restore Git's working-tree line endings, including on Windows.
        git(horizon, "checkout", "--", "value.txt")
        self.compile()
        self.assertEqual((self.build / "built.txt").read_text(), f"{self.new} {self.new}")
        self.assert_noop()


if __name__ == "__main__":
    unittest.main()
