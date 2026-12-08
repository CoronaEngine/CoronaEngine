"""Versioned project archives: project.json, one JSON scene per scene, indexed assets.

Scene data is handed to the existing parser as an in-memory INI configuration, so the
SDK-facing actor/camera/environment decoding has one implementation. Assets are content
addressed under assets/objects and recorded in assets/index.json.
"""
from __future__ import annotations

import configparser
import json
import uuid
from pathlib import Path, PurePosixPath
from typing import Any

from .errors import ArchiveParseError
from .portable import atomic_replace

PROJECT_FILE = "project.json"
PROJECT_SCHEMA = "corona.project/1"
SCENE_SCHEMA = "corona.scene/1"
SCENES_DIR = "scenes"
STARTUP_SCENE_ID = "main"

DEFAULT_ENVIRONMENT = {
    "sun_direction": [1.0, 1.0, 1.0],
    "sun_intensity": 200.0,
    "sky_intensity": 300.0,
    "gravity": [0.0, -9.8, 0.0],
    "floor_y": 0.0,
    "floor_restitution": 0.6,
    "fixed_dt": 1.0 / 60.0,
}


def is_project(root: Path) -> bool:
    return (root / PROJECT_FILE).is_file()


def _fail(code: str, message: str, path: Path) -> None:
    raise ArchiveParseError(code, message, path=str(path))


def _read_json(path: Path) -> dict[str, Any]:
    try:
        value = json.loads(path.read_bytes())
    except (OSError, ValueError) as exc:
        raise ArchiveParseError("INVALID_PROJECT_JSON", str(exc), path=str(path)) from exc
    if not isinstance(value, dict):
        raise ArchiveParseError("INVALID_PROJECT_JSON", "Expected a JSON object", path=str(path))
    return value


def _write_json(path: Path, value: dict[str, Any]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    atomic_replace(path, (json.dumps(value, ensure_ascii=False, indent=2) + "\n").encode("utf-8"))


def _scene_path(root: Path, relative: str) -> Path:
    if not isinstance(relative, str) or not relative or "\\" in relative:
        _fail("INVALID_SCENE_PATH", f"Invalid scene path: {relative!r}", root / PROJECT_FILE)
    candidate = (root / relative).resolve()
    if not candidate.is_relative_to(root.resolve()):
        _fail("INVALID_SCENE_PATH", "Scene path escapes the project", root / PROJECT_FILE)
    if ".." in PurePosixPath(relative).parts or PurePosixPath(relative).is_absolute():
        _fail("INVALID_SCENE_PATH", "Scene path must be relative", root / PROJECT_FILE)
    return candidate


def load_manifest(root: Path) -> dict[str, Any]:
    path = root / PROJECT_FILE
    manifest = _read_json(path)
    if manifest.get("schema") != PROJECT_SCHEMA:
        _fail("UNSUPPORTED_PROJECT_VERSION", "Unsupported project schema", path)
    scenes = manifest.get("scenes")
    if not isinstance(scenes, list) or not scenes:
        _fail("INVALID_PROJECT_JSON", "Project needs at least one scene", path)
    ids: set[str] = set()
    for entry in scenes:
        if (not isinstance(entry, dict) or not isinstance(entry.get("id"), str)
                or not isinstance(entry.get("name"), str)
                or not isinstance(entry.get("path"), str)):
            _fail("INVALID_PROJECT_JSON", "Invalid scene entry", path)
        if entry["id"] in ids:
            _fail("DUPLICATE_SCENE_ID", f"Duplicate scene id: {entry['id']}", path)
        ids.add(entry["id"])
        _scene_path(root, entry["path"])
    startup = manifest.get("startup_scene")
    if startup not in ids:
        _fail("INVALID_PROJECT_JSON", "startup_scene does not name a scene", path)
    return manifest


def _default_scene(scene_id: str, name: str) -> dict[str, Any]:
    return {
        "schema": SCENE_SCHEMA,
        "id": scene_id,
        "name": name,
        "enabled": True,
        "simulation": False,
        "environment": dict(DEFAULT_ENVIRONMENT),
        "actors": [],
        "cameras": [],
        "active_camera_id": "",
    }


def write_project(target: Path, name: str) -> None:
    """Write a fresh v2 project. `target` must already exist and be empty."""
    project_id = uuid.uuid4().hex
    scene_id = uuid.uuid4().hex
    scene_path = f"{SCENES_DIR}/main.scene.json"
    manifest = {
        "schema": PROJECT_SCHEMA,
        "id": project_id,
        "name": name,
        "startup_scene": scene_id,
        "scenes": [{"id": scene_id, "name": "Main", "path": scene_path}],
        "asset_manifest": "assets/index.json",
    }
    _write_json(target / PROJECT_FILE, manifest)
    _write_json(target / scene_path, _default_scene(scene_id, "Main"))
    (target / "assets" / "objects").mkdir(parents=True, exist_ok=True)
    _write_json(target / "assets" / "index.json", {
        "format": "corona_scene_assets", "version": 1, "bundles": [],
    })


def _find_scene(root: Path, manifest: dict[str, Any],
                scene_id: str | None = None) -> dict[str, Any]:
    entries = manifest["scenes"]
    if scene_id:
        for entry in entries:
            if entry["id"] == scene_id or entry["path"] == scene_id:
                return entry
    for entry in entries:
        if entry["id"] == manifest["startup_scene"]:
            return entry
    return entries[0]


def _state_config(state: dict[str, Any]) -> configparser.ConfigParser:
    # Lazy import: writer imports parser, while parser imports this module lazily at runtime.
    from .writer import _actor_section, _camera_section, _environment_section, _scene_section

    config = configparser.ConfigParser(interpolation=None)
    config["format"] = {"type": "corona_scene_folder", "version": "1"}
    config["scene"] = _scene_section(
        str(state.get("name") or ""), bool(state.get("enabled", True)),
        bool(state.get("simulation", False)),
    )
    config["environment"] = _environment_section(state.get("environment") or {})
    cameras = state.get("cameras") or []
    if cameras:
        config["camera"] = _camera_section({
            "cameras": cameras,
            "active_camera_id": state.get("active_camera_id") or cameras[0].get("id", ""),
        })
    actors = state.get("actors") or []
    if actors:
        config["actors"] = _actor_section(actors, {})
    return config


def load_project_scene(root: Path, manifest: dict[str, Any],
                       scene_id: str | None = None) -> dict[str, Any]:
    entry = _find_scene(root, manifest, scene_id)
    path = _scene_path(root, entry["path"])
    state = _read_json(path)
    if state.get("schema") != SCENE_SCHEMA:
        _fail("UNSUPPORTED_SCENE_VERSION", "Unsupported scene schema", path)
    if not isinstance(state.get("actors"), list) or not isinstance(state.get("cameras"), list):
        _fail("INVALID_SCENE_JSON", "actors/cameras must be arrays", path)
    if state.get("id") != entry["id"]:
        _fail("SCENE_ID_MISMATCH", "Scene id does not match project manifest", path)
    from .parser import _parse_config

    config = _state_config(state)
    parsed = _parse_config(config, root, path, entry["path"])
    parsed["project"]["name"] = manifest.get("name", parsed["project"]["name"])
    parsed["project"]["id"] = manifest.get("id", "")
    parsed["scene"]["id"] = entry["id"]
    parsed["scene"]["route"] = entry["path"]
    parsed["extensions"] = {"project": manifest, "scene": state}
    return parsed


def parse_project(path: Path) -> dict[str, Any] | None:
    """Return a parsed v2 project, or None when the path is not a v2 project."""
    source = path.expanduser().resolve()
    if source.is_file() and source.name == PROJECT_FILE:
        root = source.parent
    elif source.is_file() and source.name.endswith(".scene.json"):
        root = source.parent.parent if source.parent.name == SCENES_DIR else source.parent
    elif source.is_dir():
        root = source
    else:
        return None
    if not is_project(root):
        return None
    manifest = load_manifest(root)
    return load_project_scene(root, manifest)


def project_info(root: Path) -> dict[str, Any]:
    manifest = load_manifest(root)
    return {"name": manifest["name"], "project_path": str(root)}


def rename_project(root: Path, name: str) -> dict[str, Any]:
    manifest = load_manifest(root)
    manifest["name"] = name
    _write_json(root / PROJECT_FILE, manifest)
    return project_info(root)


def save_scene(root: Path, state: dict[str, Any], request: dict[str, Any]) -> dict[str, Any]:
    manifest = load_manifest(root)
    scene_id = state.get("id")
    if not isinstance(scene_id, str) or scene_id == "scene.ini":
        scene_id = None
    if scene_id is not None and not any(
            entry["id"] == scene_id or entry["path"] == scene_id for entry in manifest["scenes"]):
        raise ValueError("Only a scene in this project can be saved")
    entry = _find_scene(root, manifest, scene_id)
    from .portable import validate_assets

    actors = state.get("actors") or []
    if actors:
        config = _state_config({**state, "actors": actors})
        missing = validate_assets(root, {"actors": dict(config["actors"])},
                                  verify_hashes=True)
        if missing:
            raise ArchiveParseError("MISSING_SCENE_ASSET", "Scene references a missing asset",
                                    path=str(root / PROJECT_FILE),
                                    details={"diagnostics": missing})
    path = _scene_path(root, entry["path"])
    name = (request.get("metadata") or {}).get("name") or state.get("name") or entry["name"]
    entry["name"] = str(name)
    scene = {
        "schema": SCENE_SCHEMA,
        "id": entry["id"],
        "name": str(name),
        "enabled": bool(state.get("enabled", True)),
        "simulation": bool(state.get("simulation", False)),
        "environment": state.get("environment") or {},
        "actors": state.get("actors") or [],
        "cameras": state.get("cameras") or [],
        "active_camera_id": state.get("active_camera_id") or "",
    }
    _write_json(path, scene)
    _write_json(root / PROJECT_FILE, manifest)
    return {"ok": True, "status": "success", "filepath": str(path)}


def referenced_routes(root: Path) -> set[str]:
    manifest = load_manifest(root)
    routes: set[str] = set()
    for entry in manifest["scenes"]:
        state = _read_json(_scene_path(root, entry["path"]))
        for actor in state.get("actors") or []:
            route = actor.get("route")
            if isinstance(route, str) and route:
                routes.add(route)
    return routes


def validate_project(root: Path) -> dict[str, Any]:
    try:
        from .portable import validate_assets

        manifest = load_manifest(root)
        parsed = load_project_scene(root, manifest)
        missing = validate_assets(root, {}, verify_hashes=True)
        references = referenced_routes(root)
        index = _read_json(root / "assets" / "index.json")
        files = [f for bundle in index.get("bundles", []) for f in bundle.get("files", [])]
        return {
            "ok": not missing, "status": "project_v2", "path": str(root),
            "assetCount": len(files), "totalBytes": sum(f.get("size", 0) for f in files),
            "diagnostics": [*parsed.get("diagnostics", []), *missing],
            "references": sorted(references),
        }
    except ArchiveParseError as exc:
        return {"ok": False, "status": "invalid", "path": str(root),
                "assetCount": 0, "totalBytes": 0,
                "diagnostics": [exc.to_diagnostic()], "references": []}
