from __future__ import annotations

import argparse
import sys
from pathlib import Path

# Support both `python build_tools/dev.py` and `python -m build_tools.dev`.
if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from build_tools.binary_dependencies import ensure_binary_dependencies
from build_tools.git_submodules import ensure_submodules
from build_tools.git_tool import ensure_git
from build_tools.horizon_package import ensure_horizon_package
from build_tools.ninja_tool import ensure_ninja
from build_tools.tooling import ensure_proxy_bypass, ensure_tools_on_path
from build_tools.paths import REPO_ROOT
from build_tools.workflow import (
    CONFIGURATIONS,
    DEFAULT_CONFIGURATION,
    DEFAULT_TARGET_FAMILY,
    TARGET_FAMILIES,
    CommandError,
    build_dir,
    cached_ninja,
    clean_repo,
    cmake_build,
    cmake_configure,
    run_command,
    safe_remove,
    write_build_environment,
)


DEFAULT_TARGET = "corona_engine"
SUBMODULE_COMMANDS = {
    "horizon-sync": ("Horizon",),
    "editor-sync": ("CoronaEditor",),
}


VISION_TEST_TARGETS = {
    "corona_vision_render_mode_config_tests",
    "corona_lightfield_geometry_tests",
    "corona_vision_material_adapter_tests",
    "corona_vision_pipeline_key_tests",
    "corona_vision_scene_resource_tests",
    "corona_vision_interop_lifetime_tests",
    "corona_vision_device_lifetime_tests",
    "corona_vision_geometry_gpu_resource_tests",
}
# Consumer programs that live under tests/examples/: they build with the test
# family even though their names do not end in `_tests`.
TEST_CONSUMER_TARGETS = {
    "corona_sdk_scene",
    "corona_python_bridge",
}


def target_family_for_target(target: str) -> str:
    lowered = target.lower()
    if lowered in {"all", "corona_engine"}:
        return "examples"
    if target.startswith("test-") or target.startswith("vision-test") or target in VISION_TEST_TARGETS:
        return "vision-tests"
    if target.startswith("vision-"):
        return "vision"
    if (lowered.endswith("_tests") or lowered.endswith("_smoke")
            or lowered in TEST_CONSUMER_TARGETS):
        return "tests"
    return "core"


def target_family_for_targets(targets: list[str]) -> str:
    if not targets:
        return DEFAULT_TARGET_FAMILY
    families = {target_family_for_target(target) for target in targets}
    if len(families) != 1:
        choices = ", ".join(sorted(families))
        raise ValueError(
            f"Targets require different dependency families ({choices}). "
            "Configure and build one target family at a time."
        )
    return families.pop()


def install(configuration: str, target_family: str, *, update: bool = False) -> None:
    del update
    ensure_submodules(REPO_ROOT)
    ensure_binary_dependencies(REPO_ROOT)
    ensure_horizon_package(REPO_ROOT, configuration)
    write_build_environment(REPO_ROOT, configuration, target_family)


def execute(args: argparse.Namespace) -> None:
    # dev.py runs inside .venv but nothing activates it; make the environment's
    # console scripts (ninja) resolvable by every child process, and keep the
    # hosts whose downloads are faster directly off the inherited proxy.
    ensure_tools_on_path()
    ensure_proxy_bypass()
    targets = args.targets or [DEFAULT_TARGET]
    configuration = args.configuration
    target_family = args.target_family or target_family_for_targets(targets)
    if args.command != "clean":
        ensure_git()
    if args.command in {"install", "_bootstrap", "configure", "build", "build-fast", "rebuild", "update"}:
        ensure_ninja(cached_ninja(REPO_ROOT, configuration, target_family))
    if args.command == "status":
        run_command(("git", "status", "--short", "--branch"), cwd=REPO_ROOT)
        run_command(("git", "submodule", "status", "--recursive"), cwd=REPO_ROOT)
        run_command(("cmake", "--list-presets"), cwd=REPO_ROOT)
    elif args.command in {"install", "_bootstrap"}:
        install(configuration, target_family)
    elif args.command == "configure":
        install(configuration, target_family)
        cmake_configure(REPO_ROOT, configuration, target_family)
    elif args.command == "build":
        install(configuration, target_family)
        cmake_configure(REPO_ROOT, configuration, target_family)
        cmake_build(REPO_ROOT, configuration, targets, target_family)
    elif args.command == "build-fast":
        ensure_submodules(REPO_ROOT)
        ensure_binary_dependencies(REPO_ROOT)
        ensure_horizon_package(REPO_ROOT, configuration)
        write_build_environment(REPO_ROOT, configuration, target_family)
        cmake_build(REPO_ROOT, configuration, targets, target_family)
    elif args.command == "rebuild":
        safe_remove(REPO_ROOT, build_dir(REPO_ROOT, configuration, target_family))
        install(configuration, target_family)
        cmake_configure(REPO_ROOT, configuration, target_family)
        cmake_build(REPO_ROOT, configuration, targets, target_family)
    elif args.command == "update":
        install(configuration, target_family, update=True)
        cmake_configure(REPO_ROOT, configuration, target_family)
    elif args.command in SUBMODULE_COMMANDS:
        ensure_submodules(REPO_ROOT, SUBMODULE_COMMANDS[args.command])
    elif args.command == "clean":
        clean_repo(REPO_ROOT)
    else:
        raise RuntimeError(f"Unsupported command: {args.command}")


def create_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="CoronaEngine developer workflow",
        epilog=(
            "Horizon/ and CoronaEditor/ are Git submodules pinned by the superproject gitlinks. "
            "All third-party library sources are Git submodules under third_party/. "
            "Builds initialize and update them with 'git submodule update --init --recursive --depth 1'; "
            "Git protects local changes from conflicting checkouts. Pinned binary SDKs "
            "(CEF, Slang, FFmpeg) are fetched into .workspace/cache/dependencies. "
            "horizon-sync and editor-sync update the selected submodule explicitly. "
        ),
    )
    parser.add_argument(
        "command", nargs="?", default="status",
        choices=(
            "status", "install", "configure", "build", "build-fast", "rebuild", "update",
            *SUBMODULE_COMMANDS,
            "clean", "_bootstrap",
        ),
    )
    parser.add_argument("targets", nargs="*")
    parser.add_argument("--configuration", choices=CONFIGURATIONS, default=DEFAULT_CONFIGURATION)
    parser.add_argument(
        "--target-family",
        choices=TARGET_FAMILIES,
        help="Configure a named target family instead of inferring it from the build target.",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    try:
        execute(create_parser().parse_intermixed_args(argv))
        return 0
    except CommandError as error:
        print(f"[ERROR] {error}", file=sys.stderr)
        return error.returncode
    except (OSError, RuntimeError, ValueError) as error:
        print(f"[ERROR] {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
