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

import editor_operations as operations
import editor_transactions as transactions
import blueprint_codegen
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
            try:
                updated_at = int(document.get("updated_at") or 0)
            except (TypeError, ValueError):
                # 手改坏的时间戳不该让整个列表失败：按 0 处理，文档仍然列出。
                updated_at = 0
            documents.append({
                "id": str(document.get("id") or path.stem),
                "name": str(document.get("name") or path.stem),
                "updated_at": updated_at,
            })
    documents.sort(key=lambda item: item["updated_at"], reverse=True)
    return {"scene_id": scene_key, "documents": documents}


def _revision(root, blueprint_id):
    digest = hashlib.sha256(str(root).encode("utf-8"))
    for path in (_document_path(root, blueprint_id), _module_path(root, blueprint_id)):
        digest.update(hashlib.sha256(path.read_bytes()).digest() if path.is_file() else b"-")
    return digest.hexdigest()


def _check_revision(root, blueprint_id, expected):
    if expected is not None and expected != _revision(root, blueprint_id):
        operations.record(project_service.operation_session(), "blueprint", "revision.check",
                          {"documentId": blueprint_id}, status="conflict")
        raise BridgeError("CONFLICT", "蓝图或生成脚本已被其他操作修改，已停止写入，请先核对外部更改。")


def get_document(scene, blueprint_id):
    """One document plus the module currently on disk and whether it still matches."""
    root = _open_root()
    scene_key = _require_scene(scene)
    blueprint_id = _blueprint_id(blueprint_id)
    path = _document_path(root, blueprint_id)
    if not path.is_file():
        raise BridgeError("BLUEPRINT_NOT_FOUND", f"No blueprint {blueprint_id}")
    revision = _revision(root, blueprint_id)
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
        "revision": revision,
        "source": source,
        "source_stale": source_stale,
    }


def _now_millis():
    return int(time.time() * 1000)


def _validate_save(payload):
    if not isinstance(payload, dict):
        raise BridgeError("INVALID_ARGUMENT", "save payload must be an object")
    blueprint_id = _blueprint_id(payload.get("id"))
    name = payload.get("name")
    if not isinstance(name, str) or not name.strip() or len(name) > 200:
        raise BridgeError("INVALID_ARGUMENT", "name must be a non-empty string")
    graph = payload.get("graph")
    if (not isinstance(graph, dict) or not isinstance(graph.get("nodes"), list)
            or not isinstance(graph.get("edges"), list)):
        raise BridgeError("INVALID_ARGUMENT", "graph must hold nodes and edges arrays")
    if len(graph["nodes"]) > MAX_NODES or len(graph["edges"]) > MAX_EDGES:
        raise BridgeError("INVALID_ARGUMENT", "graph is too large")
    variables = payload.get("variables") or []
    if not isinstance(variables, list):
        raise BridgeError("INVALID_ARGUMENT", "variables must be an array")
    size = (len(json.dumps(graph, ensure_ascii=False).encode("utf-8"))
            + len(json.dumps(variables, ensure_ascii=False).encode("utf-8"))
            + len(name.encode("utf-8")))
    if size > MAX_PAYLOAD_BYTES:
        raise BridgeError("INVALID_ARGUMENT", f"payload is too large: {size} bytes")
    return blueprint_id, name.strip(), graph, variables


def _generate(blueprint_id, name, graph, variables):
    """Graph → module. Errors are the caller's to act on; a generator bug is ours."""
    result = blueprint_codegen.compile_graph(
        graph, variables, blueprint_id=blueprint_id, blueprint_name=name)
    if not result["ok"]:
        raise BridgeError("BLUEPRINT_COMPILE_ERROR", "蓝图有错误，未保存",
                          details={"diagnostics": result["diagnostics"]})
    try:
        compile(result["source"], f"{blueprint_id}.py", "exec")
    except SyntaxError as error:
        line = error.lineno or 1
        raise BridgeError("BLUEPRINT_SYNTAX_ERROR", f"第 {line} 行：{error.msg}",
                          details={"line": line}) from error
    return result["source"]


@transactions.document_edit
def save_document(scene, payload):
    """Compile the graph, then write the module and the graph beside the project.

    The module and manifest share a single rollback and undo boundary.
    """
    root = _open_root()
    scene_key = _require_scene(scene)
    blueprint_id, name, graph, variables = _validate_save(payload)
    source = _generate(blueprint_id, name, graph, variables)

    module_bytes = source.encode("utf-8")
    digest = hashlib.sha256(module_bytes).hexdigest()
    updated_at = _now_millis()
    document = {
        "format": SCHEMA,
        "id": blueprint_id,
        "name": name,
        "scene": scene_key,
        "updated_at": updated_at,
        "graph": graph,
        "variables": variables,
        "python": {"file": f"{blueprint_id}.py", "sha256": digest},
    }
    existing = _document_path(root, blueprint_id)
    _check_revision(root, blueprint_id, payload.get("revision"))
    previous = _read_document(existing) if existing.is_file() else {}
    if previous and previous.get("scene") != scene_key:
        # 同一份 id 属于别的场景：覆盖会把它从那个场景里偷走。
        raise BridgeError("BLUEPRINT_NOT_FOUND", f"Blueprint {blueprint_id} belongs to another scene")
    if not root.is_dir():
        raise BridgeError("SAVE_FAILED", f"Project folder is missing: {root}")
    try:
        _documents_dir(root).mkdir(parents=False, exist_ok=True)
        transactions.write({
            _module_path(root, blueprint_id): module_bytes,
            existing: (json.dumps(document, ensure_ascii=False, indent=2) + "\n").encode("utf-8"),
        }, atomic_replace)
    except OSError as error:
        raise BridgeError("SAVE_FAILED", f"Cannot write blueprint {blueprint_id}: {error}") from error
    keys = ("name", "graph", "variables")
    transactions.committed(lambda: operations.record(
        project_service.operation_session(), "blueprint", "save", {"documentId": blueprint_id},
        changes=list(operations.changes({k: previous.get(k) for k in keys},
                                       {k: document[k] for k in keys}))))
    return {"id": blueprint_id, "updated_at": updated_at, "source_stale": False,
            "revision": _revision(root, blueprint_id)}


@transactions.document_edit
def delete_document(scene, blueprint_id, revision=None):
    """Remove a document and its module; missing files are not an error."""
    root = _open_root()
    scene_key = _require_scene(scene)
    blueprint_id = _blueprint_id(blueprint_id)
    existing = _document_path(root, blueprint_id)
    if existing.is_file() and _read_document(existing).get("scene") != scene_key:
        raise BridgeError("BLUEPRINT_NOT_FOUND", f"Blueprint {blueprint_id} belongs to another scene")
    _check_revision(root, blueprint_id, revision)
    module = _module_path(root, blueprint_id)
    removed = existing.exists() or module.exists()
    if removed:
        try:
            transactions.write({existing: None, module: None})
        except OSError as error:
            raise BridgeError("FILE_OPERATION_FAILED",
                              f"Cannot delete blueprint {blueprint_id}: {error}") from error
        transactions.committed(lambda: operations.record(
            project_service.operation_session(), "blueprint", "delete", {"documentId": blueprint_id}))
    return {"deleted": removed}


def render_document(scene, payload):
    """Compile without writing: the editor's preview round trip."""
    _open_root()
    _require_scene(scene)
    if not isinstance(payload, dict):
        raise BridgeError("INVALID_ARGUMENT", "render payload must be an object")
    raw_id = payload.get("id")
    blueprint_id = _blueprint_id(raw_id) if raw_id else "bp-preview-000000"
    name = payload.get("name")
    if not isinstance(name, str) or not name.strip():
        raise BridgeError("INVALID_ARGUMENT", "name must be a non-empty string")
    graph = payload.get("graph")
    if (not isinstance(graph, dict) or not isinstance(graph.get("nodes"), list)
            or not isinstance(graph.get("edges"), list)):
        raise BridgeError("INVALID_ARGUMENT", "graph must hold nodes and edges arrays")
    variables = payload.get("variables") or []
    if not isinstance(variables, list):
        raise BridgeError("INVALID_ARGUMENT", "variables must be an array")
    result = blueprint_codegen.compile_graph(
        graph, variables, blueprint_id=blueprint_id, blueprint_name=name.strip())
    return {
        "source": result["source"],
        "line_map": [{"line": line, "node_id": node_id}
                     for line, node_id in result["line_map"].items()],
        "diagnostics": result["diagnostics"],
        "ok": result["ok"],
        "handler_count": result["handler_count"],
    }


signals.register("blueprint.list", lambda payload: list_documents(payload.get("scene")))
signals.register("blueprint.get", lambda payload: get_document(payload.get("scene"), payload.get("id")))
signals.register("blueprint.render", lambda payload: render_document(payload.get("scene"), payload))
signals.register("blueprint.save", lambda payload: save_document(payload.get("scene"), payload))
signals.register("blueprint.delete", lambda payload: delete_document(payload.get("scene"), payload.get("id"), payload.get("revision")))
