from __future__ import annotations

import argparse
import sys
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from build_tools.paths import LOCAL_RECIPES, REPO_ROOT, conanfile_path
from build_tools.ninja_tool import ensure_ninja
from build_tools.tooling import ensure_proxy_bypass, ensure_tools_on_path
from build_tools.workflow import (
    CONFIGURATIONS,
    DEFAULT_CONFIGURATION,
    CommandError,
    ensure_conan_profile,
    export_local_recipes,
    platform_setting_arguments,
    run_command,
)


RECIPE_TOGGLE_ENV = "CORONA_CONAN_EXPORT_LOCAL_RECIPES"


def reference_like(value: str) -> bool:
    return any(marker in value for marker in "/@*#:")


def validate_reference_args(args: argparse.Namespace) -> None:
    if args.reference and args.package:
        raise RuntimeError("Use either --reference or package, not both.")
    if args.reference and any((args.version, args.user, args.channel)):
        raise RuntimeError("Do not combine --reference with --version, --user, or --channel.")
    if bool(args.user) != bool(args.channel):
        raise RuntimeError("--user and --channel must be provided together.")
    if not args.package and not args.reference and any((args.version, args.user, args.channel)):
        raise RuntimeError("Package is required when using --version, --user, or --channel.")
    if args.package and reference_like(args.package) and any((args.version, args.user, args.channel)):
        raise RuntimeError("Do not combine a reference-like package with version/user/channel.")
    if args.package_id and not args.package and not args.reference:
        raise RuntimeError("--package-id requires package or --reference.")


def cache_pattern(args: argparse.Namespace) -> str:
    validate_reference_args(args)
    if args.reference:
        pattern = args.reference
    elif not args.package:
        pattern = "*"
    elif reference_like(args.package):
        pattern = args.package
    else:
        pattern = f"{args.package}/{args.version or '*'}"
        if args.user and args.channel:
            pattern += f"@{args.user}/{args.channel}"
    if args.package_id:
        if ":" in pattern:
            raise RuntimeError("Do not pass --package-id when the reference already has a package section.")
        pattern += f":{args.package_id}"
    return pattern


def reference_name(value: str) -> str:
    name = value.split("/", 1)[0].split("@", 1)[0]
    if not name:
        raise RuntimeError(f"Could not derive package name from reference: {value}")
    return name


def concrete_reference(pattern: str) -> str | None:
    if any(marker in pattern for marker in "*#:"):
        return None
    head = pattern.split("@", 1)[0]
    return pattern if head.count("/") == 1 and all(head.split("/")) else None


def list_cache(args: argparse.Namespace) -> None:
    command = ["conan", "list", cache_pattern(args), "--cache"]
    if args.package_query:
        command.extend(("--package-query", args.package_query))
    run_command(command, cwd=REPO_ROOT)


def update_cache(args: argparse.Namespace) -> None:
    if args.package_id or args.package_query:
        raise RuntimeError("--package-id and --package-query are only supported by list/remove.")
    pattern = cache_pattern(args)
    concrete = concrete_reference(pattern)
    command = ["conan", "install"]
    command.extend(("--requires", concrete)) if concrete else command.append(str(conanfile_path(REPO_ROOT)))
    profile = ensure_conan_profile(REPO_ROOT, args.configuration)
    command.extend(("-pr:a", profile, "-pr:b", profile))
    command.extend(platform_setting_arguments(args.configuration))
    command.append("--build=missing")
    update_name = reference_name(args.reference or args.package) if (args.reference or args.package) else None
    command.append(f"--update={update_name}" if update_name else "--update")
    ensure_ninja()
    export_local_recipes(REPO_ROOT, LOCAL_RECIPES, toggle_env=RECIPE_TOGGLE_ENV)
    run_command(command, cwd=REPO_ROOT)


def remove_cache(args: argparse.Namespace) -> None:
    if not args.package and not args.reference:
        raise RuntimeError("Refusing to remove without a package name or --reference.")
    pattern = cache_pattern(args)
    list_cache(args)
    if not args.force and not args.dry_run:
        if input(f"Type YES to remove global Conan cache entries matching '{pattern}': ") != "YES":
            print("[SKIP] Remove cancelled.")
            return
    command = ["conan", "remove", pattern, "--confirm"]
    if args.package_query:
        command.extend(("--package-query", args.package_query))
    if args.dry_run:
        command.append("--dry-run")
    run_command(command, cwd=REPO_ROOT)


def clear_cache(args: argparse.Namespace) -> None:
    if any((args.package, args.version, args.user, args.channel, args.reference, args.package_id, args.package_query)):
        raise RuntimeError("clear does not accept package/reference filters. Use remove instead.")
    command = ["conan", "remove", "*", "--confirm"]
    if args.dry_run:
        command.append("--dry-run")
    run_command(command, cwd=REPO_ROOT)


def create_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="CoronaEngine Conan cache maintenance")
    parser.add_argument("command", nargs="?", default="list", choices=("list", "update", "remove", "clear"))
    parser.add_argument("package", nargs="?")
    parser.add_argument("--version")
    parser.add_argument("--user")
    parser.add_argument("--channel")
    parser.add_argument("--reference")
    parser.add_argument("--package-id")
    parser.add_argument("--package-query")
    parser.add_argument("--configuration", choices=CONFIGURATIONS, default=DEFAULT_CONFIGURATION)
    parser.add_argument("--force", action="store_true")
    parser.add_argument("--dry-run", action="store_true")
    return parser


def main(argv: list[str] | None = None) -> int:
    try:
        ensure_tools_on_path()
        ensure_proxy_bypass()
        args = create_parser().parse_args(argv)
        {"list": list_cache, "update": update_cache, "remove": remove_cache, "clear": clear_cache}[args.command](args)
        return 0
    except CommandError as error:
        print(f"[ERROR] {error}", file=sys.stderr)
        return error.returncode
    except (OSError, RuntimeError, ValueError) as error:
        print(f"[ERROR] {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
