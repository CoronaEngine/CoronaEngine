"""Paths shared by build commands; never depend on the caller's working directory."""

from pathlib import Path


BUILD_TOOLS_ROOT = Path(__file__).resolve().parent
REPO_ROOT = BUILD_TOOLS_ROOT.parent
WORKSPACE_LOCK_DIR = Path("build/.locks")


def build_tools_dir(repo_root: Path) -> Path:
    return repo_root / "build_tools"
