"""Verify every pinned workspace commit is reachable from its remote.

A pin is only text: editing it by hand can point at a commit that lives in the local clone only.
Local builds keep working because the workspace is right there; CI then fails inside source
preparation with a message about fetching a ref. Ask the remotes directly instead.
"""

from __future__ import annotations

import subprocess
import sys
import tempfile
from pathlib import Path

if __package__ in (None, ""):  # `python build_tools/check_pins.py`
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from build_tools.source_workspaces import WORKSPACES, SourceWorkspace


def _git(*args: str, cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(("git", *args), cwd=cwd, capture_output=True, text=True)


def check(workspace: SourceWorkspace, *, git=_git) -> str | None:
    """Return a readable complaint when the pin is unreachable, ``None`` when it is fine."""
    with tempfile.TemporaryDirectory(prefix=f"pin-{workspace.key}-") as scratch:
        empty = git("init", "--bare", "--quiet", scratch)
        if empty.returncode != 0:
            return f"{workspace.name}: cannot create a scratch repository: {empty.stderr.strip()}"
        fetched = git("fetch", "--depth", "1", "--quiet", workspace.url, workspace.commit,
                      cwd=Path(scratch))
        if fetched.returncode == 0:
            return None
    return (f"{workspace.name}: pinned commit {workspace.commit} is not reachable from "
            f"{workspace.url} (ref '{workspace.ref}'). Push it first, or re-pin with "
            f"'{workspace.sync_command}'.")


def main(argv: list[str] | None = None) -> int:
    del argv
    failures = 0
    for workspace in WORKSPACES:
        message = check(workspace)
        if message is None:
            print(f"[ OK ] {workspace.name} {workspace.commit} ({workspace.ref})")
        else:
            failures += 1
            print(f"[FAIL] {message}", file=sys.stderr)
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
