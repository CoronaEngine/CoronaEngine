#!/usr/bin/env python3
"""Seed or merge the default plugin list into CoronaEngine.json.

The build copies the tracked default configuration next to the host on first
deployment.  A later build may add plugin defaults only when the existing
configuration has no `plugins` field; user-authored plugin lists are never
rewritten.  This helper is also used by tests so the migration rules live in
one place.
"""

from __future__ import annotations

import argparse
import copy
import json
import sys
from pathlib import Path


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
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def seed(source: Path, destination: Path, plugin_specs: list[str]) -> None:
    plugins = [parse_plugin_spec(spec) for spec in plugin_specs]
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
    if "plugins" in destination_data or not plugins:
        return

    destination_data["plugins"] = plugins
    _write_json(destination, destination_data)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Seed or merge CoronaEngine startup configuration")
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--destination", required=True, type=Path)
    parser.add_argument(
        "--plugin",
        action="append",
        default=[],
        metavar="name=...,path=...",
        help="default plugin entry to add when the destination has no plugins field",
    )
    args = parser.parse_args(argv)
    try:
        seed(args.source, args.destination, args.plugin)
    except ValueError as error:
        print(f"[Corona:Startup] {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
