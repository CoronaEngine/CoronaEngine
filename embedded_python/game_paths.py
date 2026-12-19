"""Paths owned by a game session rather than by the installed runtime.

The exported package is read-only input: saves and logs live below the user's
application-data directory. ``CORONA_GAME_USER_DIR`` overrides the root for
tests, portable builds and custom launchers.
"""
from __future__ import annotations

import json
import os
import re
import tempfile
from pathlib import Path

_SAFE_GAME_ID = re.compile(r"[^A-Za-z0-9._-]")


def _safe_component(value: str, fallback: str = "game") -> str:
    cleaned = _SAFE_GAME_ID.sub("_", str(value or "")).strip("._-")
    return cleaned or fallback


def _project_game_id(project_path: Path) -> str:
    """Use the stable project id; directory names are only a legacy fallback."""
    try:
        document = json.loads((project_path / "project.json").read_text(encoding="utf-8-sig"))
    except (OSError, ValueError):
        document = {}
    value = document.get("id") if isinstance(document, dict) else None
    if isinstance(value, str) and value.strip():
        return _safe_component(value.strip())
    return _safe_component(project_path.name)


def _user_data_base(environ=None) -> Path:
    environment = os.environ if environ is None else environ
    override = str(environment.get("CORONA_GAME_USER_DIR", "")).strip()
    if override:
        return Path(override).expanduser()
    if os.name == "nt":
        for name in ("LOCALAPPDATA", "APPDATA"):
            value = str(environment.get(name, "")).strip()
            if value:
                return Path(value)
        return Path.home() / "AppData" / "Local"
    value = str(environment.get("XDG_DATA_HOME", "")).strip()
    if value:
        return Path(value).expanduser()
    home = str(environment.get("HOME", "")).strip()
    if home:
        return Path(home).expanduser() / ".local" / "share"
    return Path(tempfile.gettempdir())


def game_user_data_dir(project_path, *, environ=None) -> Path:
    """Return the writable data directory for one game; never creates it."""
    root = Path(project_path).expanduser()
    environment = os.environ if environ is None else environ
    override = str(environment.get("CORONA_GAME_USER_DIR", "")).strip()
    if override:
        return Path(override).expanduser()
    return _user_data_base(environment) / "CoronaEngine" / "Games" / _project_game_id(root)


__all__ = ["game_user_data_dir"]
