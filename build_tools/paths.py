"""Paths shared by build commands; never depend on the caller's working directory."""

import sys
from pathlib import Path


BUILD_TOOLS_ROOT = Path(__file__).resolve().parent
REPO_ROOT = BUILD_TOOLS_ROOT.parent
WORKSPACE_LOCK_DIR = Path("build/.locks")

_LOCAL_RECIPE_NAMES = [
    "ktm", "pfr", "slang", "vulkan-memory-allocator",
    "astc-encoder", "corona-imgui",
    # Vendored to correct a source hash ConanCenter still pins to a tarball
    # GitHub no longer serves; see the recipe header.
    "kuba-zip",
]
if sys.platform == "win32":
    # These package pinned Windows x86_64 binaries. Exporting them on another host
    # shadows the Conan Center recipe with one that cannot build there (CEF has no
    # port at all; ffmpeg does), so those hosts resolve the dependency normally.
    _LOCAL_RECIPE_NAMES += ["cef-binary", "ffmpeg"]

LOCAL_RECIPES = tuple(
    f"build_tools/conan/recipes/{name}" for name in _LOCAL_RECIPE_NAMES
)


def build_tools_dir(repo_root: Path) -> Path:
    return repo_root / "build_tools"


def conanfile_path(repo_root: Path) -> Path:
    return build_tools_dir(repo_root) / "conanfile.py"


def profiles_dir(repo_root: Path) -> Path:
    return build_tools_dir(repo_root) / "conan" / "profiles"
