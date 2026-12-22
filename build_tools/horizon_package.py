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
from pathlib import Path
import shutil
import subprocess
import sys

from build_tools.build_environment import visual_studio_environment
from build_tools.file_lock import file_lock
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


def _required_artifacts(prefix: Path) -> tuple[Path, ...]:
    config = prefix / "lib" / "cmake" / "Horizon"
    generator = "ocarina_shader_header.exe" if sys.platform == "win32" else "ocarina_shader_header"
    # The deployment helper silently skips absent builtins. Detect missing modules
    # before the hosts inherit a broken runtime from an otherwise usable package.
    builtins = prefix / "bin" / "slang"
    return (
        config / "HorizonConfig.cmake",
        config / "HorizonTargets.cmake",
        config / "OcarinaShaderLibrary.cmake",
        prefix / "bin" / generator,
        prefix / "include" / "Horizon.h",
        builtins / "slang_device_math.slang",
        builtins / "slang_device_resource.slang",
        builtins / "slang_software_bvh.slang",
        builtins / "tinybvh_cwbvh.slang",
    )


def _package_is_current(package_root: Path, state: dict[str, str], configuration: str) -> bool:
    stamp = _stamp_path(package_root)
    if not stamp.is_file() or not all(p.is_file() for p in _required_artifacts(package_root / "prefix")):
        return False
    try:
        recorded = json.loads(stamp.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return False
    return (
        isinstance(recorded, dict)
        and recorded.get("source") == state
        and recorded.get("configuration") == configuration
    )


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
    # All target families for one configuration share the same build tree and prefix.
    with file_lock(package_root / "install.lock", timeout=3600):
        return _ensure_package_locked(repo_root, configuration, package_root)


def _ensure_package_locked(repo_root: Path, configuration: str, package_root: Path) -> Path:
    horizon_root = repo_root / "Horizon"
    prefix = package_root / "prefix"
    state = _source_state(horizon_root)
    if _package_is_current(package_root, state, configuration):
        print(f"[Horizon] Reusing CMake package at {prefix}", flush=True)
        return prefix

    build_dir = package_root / "build"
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
    # An interrupted installation must not be reused on the next configure.
    stamp = _stamp_path(package_root)
    stamp.unlink(missing_ok=True)
    if prefix.exists():
        shutil.rmtree(prefix)
    run_command(
        [cmake, "--install", str(build_dir), "--config", configuration, "--prefix", str(prefix)],
        cwd=repo_root, env=environment,
    )
    for artifact in _required_artifacts(prefix):
        if not artifact.is_file():
            raise RuntimeError(f"Incomplete Horizon installation, missing {artifact}")
    stamp.write_text(
        json.dumps({"source": state, "configuration": configuration, "prefix": str(prefix)}, indent=2),
        encoding="utf-8",
    )
    return prefix
