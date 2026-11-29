from __future__ import annotations

import json
import os
import platform
import shlex
import shutil
import stat
import subprocess
import sys
from pathlib import Path
from typing import Iterable, Mapping, Sequence

from build_tools.paths import WORKSPACE_LOCK_DIR, conanfile_path, profiles_dir
from build_tools.ninja_tool import probe_ninja


CONFIGURATIONS = ("Debug", "Release", "RelWithDebInfo", "MinSizeRel")
DEFAULT_CONFIGURATION = "RelWithDebInfo"
TARGET_FAMILIES = (
    "core",
    "examples",
    "tests",
    "vision",
    "vision-tests",
)
DEFAULT_TARGET_FAMILY = "examples"
BOOTSTRAP_ENV = "CORONA_DEV_BOOTSTRAP_ACTIVE"


class CommandError(RuntimeError):
    def __init__(self, command: Sequence[str], returncode: int):
        super().__init__(f"Command failed with exit code {returncode}: {subprocess.list2cmdline(command)}")
        self.command = tuple(command)
        self.returncode = returncode


def configuration_slug(configuration: str) -> str:
    if configuration not in CONFIGURATIONS:
        raise ValueError(f"Unsupported configuration: {configuration}")
    return configuration.lower()


def target_family_slug(target_family: str) -> str:
    if target_family not in TARGET_FAMILIES:
        raise ValueError(f"Unsupported target family: {target_family}")
    return target_family


def preset_name(target_family: str, configuration: str) -> str:
    return f"{target_family_slug(target_family)}-{configuration_slug(configuration)}"


def build_dir(
    repo_root: Path,
    configuration: str,
    target_family: str = DEFAULT_TARGET_FAMILY,
) -> Path:
    return repo_root / "build" / "conan" / target_family_slug(target_family) / configuration_slug(configuration)


def generators_dir(
    repo_root: Path,
    configuration: str,
    target_family: str = DEFAULT_TARGET_FAMILY,
) -> Path:
    return build_dir(repo_root, configuration, target_family) / "generators"


def host_platform_slug() -> str:
    """Short, stable name for the host operating system."""
    system = platform.system()
    if system == "Darwin":
        return "macos"
    if system in {"Windows", "Linux"}:
        return system.lower()
    raise RuntimeError(f"Unsupported host operating system: {system}")


def profile_path(repo_root: Path, configuration: str) -> Path:
    """Checked-in MSVC profile.

    Only Windows keeps its ABI matrix in the repository: the compiler version,
    runtime and runtime_type must match the Conan packages. Linux and macOS
    detect the local toolchain instead (see ensure_conan_profile).
    """
    return profiles_dir(repo_root) / f"windows-msvc-{configuration_slug(configuration)}"


def detected_profile_name(configuration: str) -> str:
    return f"corona-{host_platform_slug()}-{configuration_slug(configuration)}"


def ensure_conan_profile(repo_root: Path, configuration: str) -> str:
    """Return the ``--profile`` argument for ``conan install``.

    Windows resolves to the checked-in profile file. Everywhere else the profile
    is produced by ``conan profile detect``: pinning a compiler.version in the
    repository would break as soon as a distribution ships a different GCC, while
    detection also fills in the correct libcxx and arch for the host. ``--force``
    rewrites the profile on each run so a compiler upgrade cannot leave a stale
    detection pinning the previous version.
    """
    if platform.system() == "Windows":
        path = profile_path(repo_root, configuration)
        if not path.is_file():
            raise RuntimeError(f"Conan profile was not found: {path}")
        return str(path)
    name = detected_profile_name(configuration)
    run_command(("conan", "profile", "detect", "--force", "--name", name), cwd=repo_root)
    return name


def platform_setting_arguments(configuration: str) -> list[str]:
    """Settings a detected profile cannot supply on its own.

    The checked-in MSVC profiles pin build_type, the C++ standard and the CMake
    generator. A ``conan profile detect`` profile pins none of them, so a caller
    that omits these builds the wrong configuration with the wrong standard.
    """
    if platform.system() == "Windows":
        return []
    return [
        "-s:a", f"build_type={configuration}",
        "-s:b", f"build_type={configuration}",
        "-s:a", "compiler.cppstd=20",
        "-c:a", "tools.cmake.cmaketoolchain:generator=Ninja Multi-Config",
    ]


def assert_build_dir_matches_host(
    repo_root: Path,
    configuration: str,
    target_family: str = DEFAULT_TARGET_FAMILY,
) -> None:
    """Refuse to reuse a build directory provisioned for another host OS.

    The build directory layout is per target family and configuration only, so a
    directory created on one platform could be picked up on another (shared
    checkout, VM shared folder, restored CI cache). Conan names the environment
    script after the host platform, which makes the mismatch cheap to detect and
    far clearer than the compiler error that would follow.
    """
    generators = generators_dir(repo_root, configuration, target_family)
    if not generators.is_dir():
        return
    windows = (generators / "conanbuild.bat").is_file()
    posix = (generators / "conanbuild.sh").is_file()
    if windows == posix:
        return
    provisioned_on = "Windows" if windows else "Linux/macOS"
    if (provisioned_on == "Windows") == (platform.system() == "Windows"):
        return
    raise RuntimeError(
        f"Build directory '{build_dir(repo_root, configuration, target_family)}' was "
        f"provisioned on {provisioned_on} but this host is {platform.system()}. "
        "Run 'python build_tools/dev.py rebuild' to provision it for this host."
    )


def run_command(
    command: Sequence[str | os.PathLike[str]],
    *,
    cwd: Path,
    env: Mapping[str, str] | None = None,
    capture_output: bool = False,
    quiet: bool = False,
    check: bool = True,
) -> subprocess.CompletedProcess[str]:
    """Run a command, echoing it unless ``quiet`` is set.

    ``check=False`` returns the completed process instead of raising, which is what
    read-only probes such as ``git merge-base --is-ancestor`` need: a non-zero exit
    code there is a valid answer rather than a failure.
    """
    args = [os.fspath(value) for value in command]
    if not quiet:
        print(f"+ {subprocess.list2cmdline(args)}", flush=True)
    result = subprocess.run(
        args,
        cwd=cwd,
        env=dict(env) if env is not None else None,
        text=True,
        capture_output=capture_output,
        check=False,
    )
    if check and result.returncode != 0:
        if capture_output:
            if result.stdout:
                print(result.stdout, end="")
            if result.stderr:
                print(result.stderr, end="", file=os.sys.stderr)
        raise CommandError(args, result.returncode)
    return result


def export_local_recipes(repo_root: Path, recipes: Iterable[str], *, toggle_env: str) -> None:
    value = os.environ.get(toggle_env, "").strip().lower()
    if value in {"0", "false", "off", "no"}:
        print(f"[INFO] Skipping local Conan recipe exports because {toggle_env} is disabled.")
        return
    for relative_path in recipes:
        recipe_path = repo_root / relative_path
        if not recipe_path.is_file() and not (recipe_path / "conanfile.py").is_file():
            raise RuntimeError(f"Local Conan recipe was not found: {recipe_path}")
        run_command(("conan", "export", recipe_path), cwd=repo_root)


def conan_install(
    repo_root: Path,
    configuration: str,
    *,
    target_family: str,
    options: Iterable[str],
    recipes: Iterable[str],
    recipe_toggle_env: str,
    update: bool = False,
) -> None:
    export_local_recipes(repo_root, recipes, toggle_env=recipe_toggle_env)
    target_family = target_family_slug(target_family)
    assert_build_dir_matches_host(repo_root, configuration, target_family)
    profile = ensure_conan_profile(repo_root, configuration)
    command: list[str | os.PathLike[str]] = [
        "conan", "install", conanfile_path(repo_root), "-pr:a", profile, "-pr:b", profile,
        "-c:h", f"user.corona:target_family={target_family}",
    ]
    command.extend(platform_setting_arguments(configuration))
    for option in options:
        command.extend(("-o", option))
    command.append("--build=missing")
    if update:
        command.append("--update")
    run_command(command, cwd=repo_root)
    write_cmake_build_environment(repo_root, configuration, target_family)


def load_conan_build_environment(
    repo_root: Path,
    configuration: str,
    target_family: str = DEFAULT_TARGET_FAMILY,
) -> dict[str, str]:
    """Read the environment Conan exported for this build directory.

    Conan writes a shell-specific script: ``conanbuild.bat`` on Windows and
    ``conanbuild.sh`` elsewhere. Either one has to run in its own process and
    report the resulting environment back, because that is the only way to see
    the exported variables (toolchain and library paths) without mutating the
    caller's environment.
    """
    environment = dict(os.environ)
    generators = generators_dir(repo_root, configuration, target_family)
    if platform.system() == "Windows":
        environment_file = generators / "conanbuild.bat"
        if not environment_file.is_file():
            raise RuntimeError(f"Conan build environment was not found: {environment_file}")
        command: str | tuple[str, ...] = f'call "{environment_file}" >nul && set'
        result = subprocess.run(
            command,
            cwd=repo_root,
            shell=True,
            text=True,
            capture_output=True,
            check=False,
        )
        loaded: dict[str, str] = {}
        for line in result.stdout.splitlines():
            separator = line.find("=")
            if separator > 0:
                loaded[line[:separator]] = line[separator + 1 :]
    else:
        environment_file = generators / "conanbuild.sh"
        if not environment_file.is_file():
            raise RuntimeError(f"Conan build environment was not found: {environment_file}")
        probe = "import json, os; print(json.dumps(dict(os.environ)))"
        command = (
            "/bin/sh",
            "-c",
            f". {shlex.quote(str(environment_file))} >/dev/null && "
            f"{shlex.quote(sys.executable)} -c {shlex.quote(probe)}",
        )
        result = subprocess.run(
            command,
            cwd=repo_root,
            text=True,
            capture_output=True,
            check=False,
        )
        loaded = json.loads(result.stdout) if result.returncode == 0 and result.stdout.strip() else {}

    if result.returncode != 0:
        if result.stderr:
            print(result.stderr, end="", file=os.sys.stderr)
        failed_command = (command,) if isinstance(command, str) else command
        raise CommandError(failed_command, result.returncode)

    for name, value in loaded.items():
        _set_environment_value(environment, name, value)
    return environment


def _set_environment_value(environment: dict[str, str], name: str, value: str) -> None:
    matches = [key for key in environment if key.casefold() == name.casefold()]
    canonical_name = matches[0] if matches else name
    for key in matches:
        del environment[key]
    environment[canonical_name] = value


def _environment_value(environment: Mapping[str, str], name: str) -> str | None:
    for key, value in environment.items():
        if key.casefold() == name.casefold():
            return value
    return None


def _cmake_bracket(value: str) -> str:
    equals = ""
    while f"]{equals}]" in value:
        equals += "="
    return f"[{equals}[{value}]{equals}]"


def write_cmake_build_environment(
    repo_root: Path,
    configuration: str,
    target_family: str = DEFAULT_TARGET_FAMILY,
) -> Path:
    environment = load_conan_build_environment(repo_root, configuration, target_family)
    output = generators_dir(repo_root, configuration, target_family) / "dev_build_environment.cmake"
    names = (
        # POSIX toolchains resolve the compiler and libraries through these; the
        # MSVC variables below are Windows-only and are simply absent elsewhere.
        "PATH", "CC", "CXX", "PKG_CONFIG_PATH", "LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH",
        "INCLUDE", "LIB", "LIBPATH", "VCINSTALLDIR", "VCToolsInstallDir",
        "VSINSTALLDIR", "WindowsSdkDir", "WindowsSDKVersion", "UniversalCRTSdkDir", "UCRTVersion",
    )
    lines = ["# Generated by build_tools/workflow.py. Do not edit."]
    for name in names:
        value = _environment_value(environment, name)
        if value:
            lines.append(f"set(ENV{{{name}}} {_cmake_bracket(value)})")
    output.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return output


def cmake_configure(
    repo_root: Path,
    configuration: str,
    target_family: str = DEFAULT_TARGET_FAMILY,
) -> None:
    environment = load_conan_build_environment(repo_root, configuration, target_family)
    environment[BOOTSTRAP_ENV] = "1"
    run_command(("cmake", "--preset", preset_name(target_family, configuration)), cwd=repo_root, env=environment)


def _cache_value(cache_file: Path, name: str) -> str | None:
    prefix = f"{name}:"
    for line in cache_file.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.startswith(prefix) and "=" in line:
            return line.split("=", 1)[1]
    return None


def assert_cache_matches_repo(
    repo_root: Path,
    configuration: str,
    target_family: str = DEFAULT_TARGET_FAMILY,
) -> None:
    expected_build = build_dir(repo_root, configuration, target_family).resolve()
    cache_file = expected_build / "CMakeCache.txt"
    if not cache_file.is_file():
        raise RuntimeError(f"CMake cache was not found: {cache_file}. Run configure/build first.")
    source_dir = _cache_value(cache_file, "CMAKE_HOME_DIRECTORY")
    if source_dir and Path(source_dir).resolve() != repo_root.resolve():
        raise RuntimeError(f"CMake cache belongs to '{source_dir}', not '{repo_root}'. Run rebuild.")
    cache_dir = _cache_value(cache_file, "CMAKE_CACHEFILE_DIR")
    if cache_dir and Path(cache_dir).resolve() != expected_build:
        raise RuntimeError(f"CMake cache directory is '{cache_dir}', not '{expected_build}'. Run rebuild.")


def cached_ninja(repo_root: Path, configuration: str, target_family: str = DEFAULT_TARGET_FAMILY) -> str | None:
    cache = build_dir(repo_root, configuration, target_family) / "CMakeCache.txt"
    if cache.is_file() and (_cache_value(cache, "CMAKE_GENERATOR") or "").startswith("Ninja"):
        return _cache_value(cache, "CMAKE_MAKE_PROGRAM")
    return None


def repair_ninja_cache(repo_root: Path, configuration: str, target_family: str) -> None:
    cache = build_dir(repo_root, configuration, target_family) / "CMakeCache.txt"
    if not (_cache_value(cache, "CMAKE_GENERATOR") or "").startswith("Ninja"):
        return
    executable = _cache_value(cache, "CMAKE_MAKE_PROGRAM")
    if not executable or not probe_ninja(executable):
        # cmake --build starts the cached executable before CMake can regenerate.
        # Refresh PATH in the generated environment before repairing the cache.
        print("[Ninja] Reconfiguring because the cached build executable is unavailable.", flush=True)
        write_cmake_build_environment(repo_root, configuration, target_family)
        cmake_configure(repo_root, configuration, target_family)


def cmake_build(
    repo_root: Path,
    configuration: str,
    targets: str | Sequence[str],
    target_family: str = DEFAULT_TARGET_FAMILY,
) -> None:
    """Build one or more targets in a single cmake invocation.

    `cmake --build --target` accepts several targets, and building them together is what
    callers expect from `dev.py build A B C`. Passing only the first one used to silently
    drop the rest, which made "did my test targets get rebuilt?" impossible to answer.
    """
    if isinstance(targets, str):
        targets = (targets,)
    requested = [target for target in targets if target]
    if not requested:
        raise ValueError("cmake_build requires at least one target")

    assert_cache_matches_repo(repo_root, configuration, target_family)
    repair_ninja_cache(repo_root, configuration, target_family)
    environment = load_conan_build_environment(repo_root, configuration, target_family)
    run_command(
        ("cmake", "--build", "--preset", preset_name(target_family, configuration), "--target", *requested),
        cwd=repo_root,
        env=environment,
    )


def safe_remove(repo_root: Path, path: Path) -> None:
    root = repo_root.resolve()
    target = path.resolve()
    if target == root or not target.is_relative_to(root):
        raise RuntimeError(f"Refusing to remove path outside repository root: {target}")
    if not target.exists():
        print(f"[INFO] Not found: {target.relative_to(root)}")
        return
    print(f"[INFO] Removing {target}")
    if target.is_dir() and not target.is_symlink():
        def remove_readonly(function, filename, error):
            # Git objects are read-only on Windows. Do not mask other failures.
            if (os.name == "nt" and isinstance(error, PermissionError)
                    and function in (os.unlink, os.rmdir)
                    and not os.stat(filename).st_mode & stat.S_IWRITE):
                os.chmod(filename, stat.S_IREAD | stat.S_IWRITE)
                function(filename)
            else:
                raise error

        if sys.version_info >= (3, 12):
            shutil.rmtree(target, onexc=remove_readonly)
        else:
            shutil.rmtree(target, onerror=lambda func, name, exc: remove_readonly(func, name, exc[1]))
    else:
        target.unlink()


def clean_repo(repo_root: Path) -> None:
    root = repo_root.resolve()
    build_root = root / "build"
    if build_root.exists():
        # Keep lock files in place, even when unlocked: another process may have
        # already opened one. Removing/recreating it would split the OS lock.
        paths = [path for path in build_root.iterdir() if path != root / WORKSPACE_LOCK_DIR]
        for path in (build_root, *paths):
            if path.resolve() != path:
                raise RuntimeError(f"Refusing to clean redirected build path: {path}")
        for path in paths:
            safe_remove(root, path)
    for relative_path in ("install", "out", "dist"):
        safe_remove(root, root / relative_path)
