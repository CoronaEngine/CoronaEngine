"""Build and install the pinned Horizon standalone CMake package.

CoronaEngine consumes Horizon through ``find_package(Horizon CONFIG REQUIRED)``.
This helper turns the checked-out ``Horizon/`` submodule into an installed
package prefix under the git-ignored workspace cache before the parent CMake
configure step runs. The package build is keyed by the Horizon commit, local
changes and configuration, so repeated configure/build commands reuse it.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

from build_tools.build_environment import visual_studio_environment
from build_tools.binary_dependencies import ensure_macos_slang_runtime
from build_tools.workflow import configuration_slug, run_command


PACKAGE_LAYOUT_VERSION = 3


def _source_state(horizon_root: Path) -> dict[str, str]:
    def git(*args: str) -> bytes:
        result = subprocess.run(
            ["git", "-C", str(horizon_root), *args],
            capture_output=True, check=True,
        )
        return result.stdout

    head = git("rev-parse", "HEAD").decode().strip()
    status = git("status", "--porcelain").decode()
    diff = git("diff", "HEAD", "--binary")
    dirty = hashlib.sha256(status.encode() + b"\0" + diff).hexdigest()
    return {"head": head, "dirty": dirty, "layout": str(PACKAGE_LAYOUT_VERSION)}


def horizon_package_root(repo_root: Path, configuration: str) -> Path:
    return Path(repo_root).resolve() / ".workspace" / "horizon-package" / configuration_slug(configuration)


def horizon_package_prefix(repo_root: Path, configuration: str) -> Path:
    return horizon_package_root(repo_root, configuration) / "prefix"


def _stamp_path(package_root: Path) -> Path:
    return package_root / "stamp.json"


def _package_is_current(package_root: Path, state: dict[str, str], configuration: str) -> bool:
    stamp = _stamp_path(package_root)
    config_file = package_root / "prefix" / "lib" / "cmake" / "Horizon" / "HorizonConfig.cmake"
    if not stamp.is_file() or not config_file.is_file():
        return False
    try:
        recorded = json.loads(stamp.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return False
    return recorded.get("source") == state and recorded.get("configuration") == configuration


def ensure_horizon_package(repo_root: Path, configuration: str) -> Path:
    """Build and install Horizon's package unless the cached prefix is current."""
    repo_root = Path(repo_root).resolve()
    horizon_root = repo_root / "Horizon"
    if not (horizon_root / "CMakeLists.txt").is_file():
        raise RuntimeError(
            f"Horizon workspace was not prepared at {horizon_root}. "
            "Run 'git submodule update --init --recursive --depth 1' first."
        )
    package_root = horizon_package_root(repo_root, configuration)
    prefix = package_root / "prefix"
    state = _source_state(horizon_root)
    if _package_is_current(package_root, state, configuration):
        if sys.platform == "darwin":
            ensure_macos_slang_runtime(prefix / "lib" / "horizon" / "slang" / "lib", repo_root)
        print(f"[Horizon] Reusing CMake package at {prefix}", flush=True)
        return prefix

    build_dir = package_root / "build"
    package_root.mkdir(parents=True, exist_ok=True)
    environment = visual_studio_environment()
    cmake = shutil.which("cmake") or "cmake"
    ninja = shutil.which("ninja")
    configure = [
        cmake, "-S", str(horizon_root), "-B", str(build_dir),
        "-G", "Ninja Multi-Config",
    ]
    if ninja:
        configure.append(f"-DCMAKE_MAKE_PROGRAM={Path(ninja).resolve()}")
    configure += [
        f"-DHORIZON_DEV_CONFIGURATION={configuration}",
        "-DCMAKE_POSITION_INDEPENDENT_CODE=ON",
        "-DHORIZON_DEV_TARGET_FAMILY=engine",
        "-DHORIZON_BUILD_ENGINE=ON",
        "-DHORIZON_BUILD_OCARINA=ON",
        "-DHORIZON_BUILD_EXAMPLES=OFF",
        "-DHORIZON_BUILD_TESTS=OFF",
        "-DHORIZON_BUILD_OCARINA_TESTS=OFF",
        "-DHORIZON_INSTALL_PACKAGE=ON",
        f"-DCMAKE_INSTALL_PREFIX={prefix}",
    ]
    # Horizon installs shared libraries and helper executables into different
    # prefix directories. Give ELF/Mach-O artifacts relative install paths so
    # the installed SDK and build-time tools work after relocation without a
    # process-wide LD_LIBRARY_PATH/DYLD_LIBRARY_PATH.
    if os.name != "nt":
        if sys.platform == "darwin":
            rpaths = "@loader_path;@loader_path/../lib;@loader_path/../lib/horizon/slang/lib"
        else:
            rpaths = "$ORIGIN;$ORIGIN/../lib;$ORIGIN/../lib/horizon/slang/lib"
        configure.append(f"-DCMAKE_INSTALL_RPATH={rpaths}")
    parent_venv = repo_root / ".venv"
    if (parent_venv / "pyvenv.cfg").is_file():
        configure.append(f"-DHORIZON_VENV={parent_venv}")
    else:
        configure.append(f"-DHORIZON_PYTHON={sys.executable}")

    print(f"[Horizon] Building standalone CMake package into {prefix}", flush=True)
    run_command(configure, cwd=repo_root, env=environment)
    run_command(
        [cmake, "--build", str(build_dir), "--config", configuration,
         "--target", "HorizonPackageArtifacts"],
        cwd=repo_root, env=environment,
    )
    if prefix.exists():
        shutil.rmtree(prefix)
    run_command(
        [cmake, "--install", str(build_dir), "--config", configuration, "--prefix", str(prefix)],
        cwd=repo_root, env=environment,
    )
    if sys.platform == "darwin":
        ensure_macos_slang_runtime(prefix / "lib" / "horizon" / "slang" / "lib", repo_root)
    stamp = _stamp_path(package_root)
    stamp.write_text(
        json.dumps({"source": state, "configuration": configuration, "prefix": str(prefix)}, indent=2),
        encoding="utf-8",
    )
    return prefix
