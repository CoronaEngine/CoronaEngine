"""Blueprint documents live in the project: one graph file and one generated module.

The page posts the graph and the Python it generated over the editor signal channel;
this module validates both, writes them beside the project and reports the result. It
never generates code and never touches actors — the generated module carries its own
``__line_map__`` for the game runtime.
"""
from __future__ import annotations

import hashlib
import json
import re
import time
from pathlib import Path

import project_service
import signals
from archive.portable import atomic_replace
from errors import BridgeError

SCHEMA = "corona.blueprint/1"
FOLDER = "blueprints"
ID_PATTERN = re.compile(r"^bp-[0-9a-z]+-[0-9a-z]{6}$")
MAX_PAYLOAD_BYTES = 2 * 1024 * 1024
MAX_NODES = 500
MAX_EDGES = 1000


def _open_root():
    root = project_service.project_root()
    if root is None:
        raise BridgeError("NO_ACTIVE_PROJECT", "No project is open")
    return Path(root)


def _require_scene(scene):
    key = project_service.scene_key(scene)
    if key is None:
        raise BridgeError("NO_SCENE_KEY", f"Scene {scene!r} is not part of the open project")
    return key


def _blueprint_id(raw):
    if not isinstance(raw, str) or ID_PATTERN.fullmatch(raw) is None:
        raise BridgeError("INVALID_ARGUMENT", f"Invalid blueprint id: {raw!r}")
    return raw


def _documents_dir(root):
    return root / FOLDER


def _document_path(root, blueprint_id):
    return _documents_dir(root) / f"{blueprint_id}.json"


def _module_path(root, blueprint_id):
    return _documents_dir(root) / f"{blueprint_id}.py"


def _read_document(path):
    try:
        document = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise BridgeError("BLUEPRINT_NOT_FOUND", f"Cannot read {path.name}: {error}") from error
    if not isinstance(document, dict):
        raise BridgeError("BLUEPRINT_NOT_FOUND", f"{path.name} is not a blueprint document")
    return document


def list_documents(scene):
    """Every blueprint of this project scene, newest first."""
    root = _open_root()
    scene_key = _require_scene(scene)
    folder = _documents_dir(root)
    documents = []
    if folder.is_dir():
        for path in sorted(folder.glob("*.json")):
            try:
                document = json.loads(path.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                continue
            if not isinstance(document, dict):
                continue
            if document.get("format") != SCHEMA or document.get("scene") != scene_key:
                continue
            documents.append({
                "id": str(document.get("id") or path.stem),
                "name": str(document.get("name") or path.stem),
                "updated_at": int(document.get("updated_at") or 0),
            })
    documents.sort(key=lambda item: item["updated_at"], reverse=True)
    return {"scene_id": scene_key, "documents": documents}


def get_document(scene, blueprint_id):
    """One document plus the module currently on disk and whether it still matches."""
    root = _open_root()
    scene_key = _require_scene(scene)
    blueprint_id = _blueprint_id(blueprint_id)
    path = _document_path(root, blueprint_id)
    if not path.is_file():
        raise BridgeError("BLUEPRINT_NOT_FOUND", f"No blueprint {blueprint_id}")
    document = _read_document(path)
    if document.get("scene") != scene_key:
        raise BridgeError("BLUEPRINT_NOT_FOUND", f"Blueprint {blueprint_id} is another scene's")

    module = _module_path(root, blueprint_id)
    source = ""
    source_stale = True
    if module.is_file():
        raw = module.read_bytes()
        source = raw.decode("utf-8", errors="replace")
        expected = (document.get("python") or {}).get("sha256")
        source_stale = expected != hashlib.sha256(raw).hexdigest()

    return {
        "id": blueprint_id,
        "name": str(document.get("name") or blueprint_id),
        "updated_at": int(document.get("updated_at") or 0),
        "graph": document.get("graph") or {"version": 1, "nodes": [], "edges": []},
        "variables": document.get("variables") or [],
        "source": source,
        "source_stale": source_stale,
    }


def _now_millis():
    return int(time.time() * 1000)


signals.register("blueprint.list", lambda payload: list_documents(payload.get("scene")))
signals.register("blueprint.get", lambda payload: get_document(payload.get("scene"), payload.get("id")))
