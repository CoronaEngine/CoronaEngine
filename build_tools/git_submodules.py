"""Prepare the source submodules (Horizon/ and CoronaEditor/).

The superproject gitlinks pin the exact commits; URLs, paths and the shallow
clone preference live in ``.gitmodules``. Build entry points initialize and
update the submodules with a clone depth of one, so there is no second list of
pins to maintain and Git itself protects local changes during updates.
"""
from __future__ import annotations

from pathlib import Path
from typing import Iterable

from build_tools.file_lock import file_lock
from build_tools.paths import WORKSPACE_LOCK_DIR
from build_tools.workflow import run_command


SUBMODULE_CLONE_DEPTH = 1


def ensure_submodules(repo_root: Path, paths: Iterable[str] = ()) -> None:
    """Initialize and update submodules to their gitlinked commits.

    ``paths`` limits the update to the named submodule paths. The process lock
    serializes concurrent configure/build invocations; Git still refuses any
    checkout that would overwrite local work instead of force-resetting it.
    """
    root = Path(repo_root).resolve()
    lock_path = root / WORKSPACE_LOCK_DIR / "submodules.lock"
    with file_lock(lock_path):
        command = [
            "git", "-C", root,
            "submodule", "update",
            "--init", "--recursive", "--checkout",
            "--depth", str(SUBMODULE_CLONE_DEPTH),
        ]
        selected = tuple(str(path) for path in paths)
        if selected:
            command.extend(("--", *selected))
        run_command(command, cwd=root)
