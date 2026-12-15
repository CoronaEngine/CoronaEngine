"""Submodule preparation contract, exercised for both dependencies with local Git remotes."""

from __future__ import annotations

import contextlib
import io
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from build_tools.git_submodules import SUBMODULE_CLONE_DEPTH, ensure_submodules
from build_tools.workflow import CommandError


GIT_CONFIG = (
    "-c", "user.name=CoronaEngine Tests",
    "-c", "user.email=tests@example.invalid",
    "-c", "commit.gpgsign=false",
)
SUBMODULES = ("Horizon", "CoronaEditor")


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


class SubmodulePreparationTests(unittest.TestCase):
    def setUp(self) -> None:
        self._temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self._temporary.cleanup)
        self.root = Path(self._temporary.name).resolve()

        # Local file transports are offline fixtures; permit them only inside this test.
        transport = mock.patch.dict(
            os.environ, {"GIT_ALLOW_PROTOCOL": "file", "GIT_TERMINAL_PROMPT": "0"}
        )
        transport.start()
        self.addCleanup(transport.stop)

        self.remotes = {name: self._make_remote(name) for name in SUBMODULES}
        self.source = self.root / "CoronaEngine"
        self.source.mkdir()
        git(self.source, "init", "-b", "main")
        (self.source / "README.md").write_text("engine\n", encoding="utf-8")
        git(self.source, "add", "README.md")
        git(self.source, "commit", "-m", "engine")
        for name in SUBMODULES:
            git(
                self.source, "-c", "protocol.file.allow=always",
                "submodule", "add", self.remotes[name]["uri"], name,
            )
            git(self.source, "config", "-f", ".gitmodules", f"submodule.{name}.shallow", "true")
        git(self.source, "add", ".gitmodules", *SUBMODULES)
        git(self.source, "commit", "-m", "add source submodules")
        self.pinned = {name: git(self.source / name, "rev-parse", "HEAD") for name in SUBMODULES}
        self._consumers = 0

    def _make_remote(self, name: str) -> dict:
        seed = self.root / f"{name}-seed"
        seed.mkdir()
        git(seed, "init", "-b", "main")
        (seed / "file.txt").write_text("one\n", encoding="utf-8")
        git(seed, "add", "file.txt")
        git(seed, "commit", "-m", "one")
        origin = self.root / f"{name}-origin.git"
        git(self.root, "clone", "--bare", seed.as_posix(), origin.as_posix())
        uri = origin.as_uri()
        git(seed, "remote", "add", "origin", uri)
        (seed / "file.txt").write_text("two\n", encoding="utf-8")
        git(seed, "commit", "-am", "two")
        git(seed, "push", "origin", "main")

        def advance(content: str) -> str:
            (seed / "file.txt").write_text(content, encoding="utf-8")
            git(seed, "commit", "-am", content.strip())
            git(seed, "push", "origin", "main")
            return git(seed, "rev-parse", "HEAD")

        return {"seed": seed, "origin": origin, "uri": uri, "advance": advance}

    def _clone_super_without_submodules(self) -> Path:
        self._consumers += 1
        consumer = self.root / f"consumer {self._consumers}"
        git(self.root, "clone", self.source.as_uri(), consumer.as_posix())
        for name in SUBMODULES:
            # A plain clone materializes empty submodule directories only.
            self.assertFalse((consumer / name / ".git").exists())
            self.assertEqual(list((consumer / name).iterdir()), [])
        return consumer

    def _update_gitlink_in_source(self, name: str, commit: str) -> None:
        git(self.source, "update-index", "--cacheinfo", f"160000,{commit},{name}")
        git(self.source, "commit", "-m", f"pin {name} at {commit[:12]}")

    def _silently_prepare(self, repo_root: Path, paths=()) -> None:
        with contextlib.redirect_stdout(io.StringIO()):
            ensure_submodules(repo_root, paths)

    def test_missing_submodules_are_cloned_shallow_at_gitlinks(self) -> None:
        self.assertEqual(SUBMODULE_CLONE_DEPTH, 1)
        consumer = self._clone_super_without_submodules()
        self._silently_prepare(consumer)
        for name in SUBMODULES:
            worktree = consumer / name
            self.assertTrue((worktree / ".git").is_file(), "submodule uses the superproject Git dir")
            self.assertEqual(git(worktree, "rev-parse", "HEAD"), self.pinned[name])
            self.assertEqual(git(worktree, "rev-parse", "--is-shallow-repository"), "true")
            self.assertEqual(git(worktree, "rev-list", "--count", "HEAD"), "1")

    def test_update_uses_gitlinks_and_can_target_one_submodule(self) -> None:
        consumer = self._clone_super_without_submodules()
        self._silently_prepare(consumer)
        updated = self.remotes["Horizon"]["advance"]("three\n")
        self._update_gitlink_in_source("Horizon", updated)
        git(consumer, "pull", "--ff-only")

        self._silently_prepare(consumer, ("Horizon",))
        self.assertEqual(git(consumer / "Horizon", "rev-parse", "HEAD"), updated)
        self.assertEqual(git(consumer / "CoronaEditor", "rev-parse", "HEAD"), self.pinned["CoronaEditor"])
        self.assertEqual(git(consumer / "Horizon", "rev-parse", "--is-shallow-repository"), "true")

        self._silently_prepare(consumer)
        self.assertEqual(git(consumer / "CoronaEditor", "rev-parse", "HEAD"), self.pinned["CoronaEditor"])

    def test_dirty_submodule_at_its_gitlink_is_left_along(self) -> None:
        consumer = self._clone_super_without_submodules()
        self._silently_prepare(consumer)
        (consumer / "Horizon" / "file.txt").write_text("local work\n", encoding="utf-8")
        self._silently_prepare(consumer)
        self.assertEqual((consumer / "Horizon" / "file.txt").read_text(encoding="utf-8"), "local work\n")
        self.assertEqual(git(consumer / "Horizon", "rev-parse", "HEAD"), self.pinned["Horizon"])

    def test_conflicting_update_is_refused_and_can_be_retried(self) -> None:
        consumer = self._clone_super_without_submodules()
        self._silently_prepare(consumer)
        horizon = consumer / "Horizon"
        (horizon / "file.txt").write_text("precious local edit\n", encoding="utf-8")
        updated = self.remotes["Horizon"]["advance"]("remote update\n")
        self._update_gitlink_in_source("Horizon", updated)
        git(consumer, "pull", "--ff-only")

        with self.assertRaises(CommandError):
            self._silently_prepare(consumer)
        self.assertEqual((horizon / "file.txt").read_text(encoding="utf-8"), "precious local edit\n")
        self.assertEqual(git(horizon, "rev-parse", "HEAD"), self.pinned["Horizon"])

        git(horizon, "checkout", "--", "file.txt")
        self._silently_prepare(consumer)
        self.assertEqual(git(horizon, "rev-parse", "HEAD"), updated)
        self.assertEqual((horizon / "file.txt").read_text(encoding="utf-8"), "remote update\n")


if __name__ == "__main__":
    unittest.main()
