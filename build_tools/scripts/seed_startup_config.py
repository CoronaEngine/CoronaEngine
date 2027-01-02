#!/usr/bin/env python3
"""Seed or merge the default plugin list into CoronaEngine.json.

A manifest may opt into upgrading an exact older generated plugin list.
Empty, disabled and customized lists are preserved.
"""

from __future__ import annotations

import argparse
import copy
import json
import re
import sys
import tempfile
from pathlib import Path


def _valid_version_part(text):
    digits = text.lstrip("0") or "0"
    return len(digits) <= 10 and int(digits) <= 4294967295


def _dependency_name(dep):
    # Both tools ship standalone. Match the numeric host grammar without loading DLLs.
    if isinstance(dep, str):
        return dep
    if (isinstance(dep, dict) and set(dep) == {"name", "version"}
            and isinstance(dep["name"], str) and isinstance(dep["version"], str)
            and re.fullmatch(r"(?:>=|<=|==|>|<|=)?[0-9]+(?:[.][0-9]+){0,2}", dep["version"])
            and all(_valid_version_part(n) for n in re.findall(r"[0-9]+", dep["version"]))):
        return dep["name"]
    return ""


def parse_plugin_spec(spec: str) -> dict:
    values: dict[str, str] = {}
    for raw_part in spec.split(","):
        part = raw_part.strip()
        if not part:
            continue
        if "=" not in part:
            raise ValueError(f"invalid plugin argument (expected key=value): {spec!r}")
        key, value = (item.strip() for item in part.split("=", 1))
        if key not in {"name", "path"}:
            raise ValueError(f"unknown plugin argument key: {key!r}")
        if not value:
            raise ValueError(f"plugin argument {key!r} must not be empty")
        if key in values:
            raise ValueError(f"duplicate plugin argument key: {key!r}")
        values[key] = value
    if set(values) != {"name", "path"}:
        raise ValueError("plugin argument requires both name and path")
    return {
        "name": values["name"],
        "path": values["path"],
        "enabled": True,
        "options": {},
    }


def _read_object(path: Path) -> dict:
    try:
        data = json.loads(path.read_text(encoding="utf-8-sig"))
    except json.JSONDecodeError as error:
        raise ValueError(f"invalid JSON in {path}: {error}") from error
    except OSError as error:
        raise ValueError(f"cannot read {path}: {error}") from error
    if not isinstance(data, dict):
        raise ValueError(f"root of {path} must be an object")
    return data


def _write_json(path: Path, data: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as tmp:
        staged = Path(tmp.name)
    try:
        staged.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        staged.replace(path)
    finally:
        staged.unlink(missing_ok=True)


def manifest_default(path: Path, binary: str) -> dict:
    return _startup_entry(path, binary, _read_object(path))


def _startup_entry(path: Path, binary: str, manifest: dict) -> dict:
    name = manifest.get("name")
    if name != path.parent.name or not binary or "/" in binary or "\\" in binary:
        raise ValueError(f"invalid plugin identity in {path}")
    config = manifest.get("startup", {})
    if not isinstance(config, dict) or set(config) - {"enabled", "required", "dependencies", "options"}:
        raise ValueError(f"invalid startup fields in {path}")
    for flag in ("enabled", "required"):
        if flag in config and not isinstance(config[flag], bool):
            raise ValueError(f"{flag} must be boolean in {path}")
    deps = config.get("dependencies", [])
    if not isinstance(deps, list) or not all(_dependency_name(d) for d in deps):
        raise ValueError(f"invalid dependencies in {path}")
    if len(set(map(_dependency_name, deps))) != len(deps):
        raise ValueError(f"duplicate dependencies in {path}")
    if not isinstance(config.get("options", {}), dict):
        raise ValueError(f"invalid options in {path}")
    return {"name": name, "path": f"plugins/{name}/{binary}", "enabled": True, "options": {}, **config}


def seed(source: Path, destination: Path, plugin_specs: list[str], manifests=()) -> None:
    plugins = [parse_plugin_spec(spec) for spec in plugin_specs]
    migrations = []
    for path, binary in manifests:
        manifest = _read_object(Path(path))
        entry = _startup_entry(Path(path), binary, manifest)
        plugins.append(entry)
        if "migrate_from_defaults" in manifest:
            legacy = manifest["migrate_from_defaults"]
            if not isinstance(legacy, list) or not legacy or not all(isinstance(n, str) and n for n in legacy):
                raise ValueError(f"invalid migrate_from_defaults in {path}")
            if entry["enabled"]:
                migrations.append((entry, legacy))
    source_data = _read_object(source)

    if not destination.exists():
        if not plugins:
            destination.parent.mkdir(parents=True, exist_ok=True)
            destination.write_bytes(source.read_bytes())
            return

        data = copy.deepcopy(source_data)
        existing = data.get("plugins", [])
        if not isinstance(existing, list):
            raise ValueError("source configuration plugins field must be an array")
        data["plugins"] = [*existing, *plugins]
        _write_json(destination, data)
        return

    destination_data = _read_object(destination)
    if not plugins:
        return
    if "plugins" in destination_data:
        previous = destination_data["plugins"]
        if not previous:
            return
        for new, legacy in migrations:
            defaults = [p for p in plugins if p is not new]
            if (legacy == [p["name"] for p in defaults] and previous == defaults
                    and all(p["enabled"] is True for p in previous)):
                print(f"[Corona:Startup] Migrating old defaults in {destination}: adding {new['name']}")
                break
        else:
            return

    destination_data["plugins"] = plugins
    _write_json(destination, destination_data)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Seed or merge CoronaEngine startup configuration")
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--destination", required=True, type=Path)
    parser.add_argument("--manifest", action="append", nargs=2, default=[], metavar=("FILE", "BINARY"))
    parser.add_argument(
        "--plugin",
        action="append",
        default=[],
        metavar="name=...,path=...",
        help="default plugin entry to add when the destination has no plugins field",
    )
    args = parser.parse_args(argv)
    try:
        seed(args.source, args.destination, args.plugin, args.manifest)
    except ValueError as error:
        print(f"[Corona:Startup] {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
