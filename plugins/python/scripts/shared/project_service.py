"""Open, save and import scenes through the scene SDK.

Python owns the files; the engine owns the scene. Every call parses or writes the archive
format, then asks the SDK for the live objects through reflection. A refusal is a
`BridgeError` with a code from the shared vocabulary; a missing resource is a diagnostic.
"""
from __future__ import annotations

from contextlib import contextmanager
import logging
import math
import os
import threading
from pathlib import Path
from typing import NamedTuple

from shared import signals
from host import native
from archive import assets as asset_store
from archive import live
from archive.errors import ArchiveParseError
from archive.parser import parse_archive
from archive.writer import save_scene
from shared.errors import BridgeError

_log = logging.getLogger(__name__)

_lock = threading.RLock()
_project = None
_before_close = None


def set_before_close(handler):
    """Let the editor release its session state while the project is still available."""
    global _before_close
    _before_close = handler


def _require_project():
    if _project is None:
        raise BridgeError("NO_ACTIVE_PROJECT", "No project is open")
    return _project


def _parse(path):
    try:
        parsed = parse_archive(str(Path(path).expanduser()))
    except ArchiveParseError as error:
        raise BridgeError("PROJECT_OPEN_FAILED", str(error)) from error
    except (OSError, ValueError) as error:
        raise BridgeError("INVALID_PROJECT_PATH", str(error)) from error
    if parsed.get("read_only"):
        raise BridgeError("INVALID_ARGUMENT", "An external scene cannot be opened as a project")
    return parsed


def _preload_textures(sdk, actors):
    """Import every material image before any actor exists.

    The render frame builds materials from the appearance graph; if a texture arrives as a path
    the frame decodes and uploads it, which stalls the DAG long enough for a blocking
    `create_actor` to time out. Importing here (script thread, before the actors) leaves the
    frame with an id it can reuse.
    """
    import logging

    paths = set()
    for actor in actors:
        appearance = live.appearance_desc(actor) or {}
        for slot in appearance.values():
            if isinstance(slot, dict) and isinstance(slot.get("texture"), dict):
                path = slot["texture"].get("path")
                if path:
                    paths.add(path)
        normal = appearance.get("normal")
        if isinstance(normal, dict) and normal.get("path"):
            paths.add(normal["path"])
    loaded = {}
    for path in sorted(paths):
        logging.getLogger(__name__).info("event=project.texture.begin path=%s", path)
        try:
            loaded[path] = getattr(sdk.texture, "import")(path)
        except Exception as error:  # a failed image must not abort the whole import
            logging.getLogger(__name__).warning(
                "event=project.texture.failed path=%s detail=%s", path, error)
    if loaded:
        logging.getLogger(__name__).info("event=project.texture.preloaded count=%d", len(loaded))
    return loaded


def _attach_preloaded(desc, loaded):
    """Replace each texture path with the id of the image imported for it."""
    appearance = desc.get("appearance") or {}
    slots = [slot for slot in appearance.values() if isinstance(slot, dict)]
    normal = appearance.get("normal")
    if isinstance(normal, dict):
        slots.append({"texture": normal})
    for slot in slots:
        texture = slot.get("texture")
        if isinstance(texture, dict):
            preloaded = loaded.get(texture.get("path"))
            if preloaded:
                texture["resource_id"] = preloaded


def _build(parsed):
    """Create the scene and every object the archive authored; leave nothing behind on failure."""
    scene_data = parsed["scene"]
    _log.info("event=project.build.begin actors=%d cameras=%d",
              len(scene_data.get("actors") or []), len(scene_data.get("cameras") or []))
    sdk = native.require()
    try:
        world = sdk.engine.create_scene(scene_data["name"])
    except Exception as error:
        raise BridgeError("SERVICE_FAILED", f"creating scene failed: {error}") from error
    scene = world.id
    _log.info("event=project.build.scene.created scene=%s", scene)
    try:
        environment = live.environment_desc(scene_data)
        if environment:
            _log.info("event=project.build.environment keys=%s", ",".join(sorted(environment)))
            lighting = environment.pop("authored_lighting", None)
            desc = live.sdk_descriptor(sdk, sdk.environment_desc(), environment)
            if lighting is None:
                world.environment = desc
            else:
                world.apply_lighting(desc, lighting)
        actors = {}
        pending_animations = []
        _log.info("event=project.build.textures.begin")
        loaded = _preload_textures(sdk, scene_data["actors"])
        _log.info("event=project.build.actors.begin count=%d", len(scene_data["actors"]))
        for index, actor in enumerate(scene_data["actors"]):
            if index < 3 or index % 100 == 0:
                _log.info("event=project.build.actor index=%d name=%s", index, actor.get("name", "?"))
            desc = live.actor_desc(actor, parsed["project_root"])
            _attach_preloaded(desc, loaded)
            try:
                handle = world.create_actor(desc=live.sdk_descriptor(sdk, sdk.actor_desc(), desc))
                matrix = (actor.get("transform") or {}).get("matrix")
                if matrix is not None:
                    if any(isinstance(value, bool) or not isinstance(value, (int, float)) for value in matrix):
                        raise ValueError("matrix entries must be numbers")
                    handle.set_matrix([float(value) for value in matrix])
                actors[actor["actor_guid"]] = handle.id
                animation = actor.get("animation") or {}
                if actor.get("route") and isinstance(animation, dict) and animation.get("clip"):
                    pending_animations.append({
                        "actor": handle,
                        "guid": actor["actor_guid"],
                        "clip": str(animation["clip"]),
                        "loop": bool(animation.get("loop", True)),
                        "speed": float(animation.get("speed", 1.0)),
                    })
            except Exception as error:
                model = (desc.get("geometry") or {}).get("model", "<no model>")
                raise BridgeError(
                    "ACTOR_CREATE_FAILED",
                    f"{actor.get('name', '?')!r} [{model}]: {error}",
                ) from error
        cameras = []
        active_id = scene_data.get("active_camera_id")
        active = None
        for camera in scene_data["cameras"]:
            desc = live.sdk_descriptor(sdk, sdk.camera_desc(), live.camera_desc(camera))
            handle = world.create_camera(desc)
            vision = live.camera_vision(camera)
            if vision:
                override_keys = ("restir_settings", "reblur_settings", "accumulation", "super_resolution", "frame_generation")
                overrides = {k: vision.pop(k) for k in override_keys if k in vision}
                settings = live.sdk_descriptor(sdk, handle.vision, vision)
                if overrides:
                    handle.apply_vision(settings, overrides)
                else:
                    handle.vision = settings
            cameras.append({"id": camera["id"], "camera": handle.id})
            if active is None or camera["id"] == active_id:
                active = (camera["id"], handle)
        if active is not None:
            active_id, camera_handle = active
            camera_handle.activate()
        if not bool(scene_data.get("enabled", True)):
            world.enabled = False
        if bool(scene_data.get("simulation", False)):
            world.simulation_enabled = True
    except Exception as error:
        world.destroy()
        if isinstance(error, BridgeError):
            raise
        raise BridgeError("SERVICE_FAILED", f"building scene failed: {error}") from error
    return {"world": world, "scene": scene, "actors": actors, "cameras": cameras, "active": active_id,
            "pending_animations": pending_animations}


def create_project(payload):
    """Create a fresh project archive and immediately open it.

    The editor's start page sends either ``base_dir`` + ``dir_stem`` (allocate a new directory)
    or an explicit ``path`` + ``name``; creation and opening are one signal so the page never
    sees a half-open project.
    """
    from archive import project as archive_project

    if payload.get("base_dir"):
        created = archive_project.create_project_in(payload)
    else:
        created = archive_project.create_project(payload)
    return open_project(created["path"])


def recent_projects(payload):
    """Return projects under the default (or supplied) project base, newest first.

    The start page renders this as a list; it no longer auto-opens the newest one.
    """
    base = Path((payload or {}).get("base_dir") or "CoronaProjects").expanduser()
    if not base.is_absolute():
        base = (Path.cwd() / base).resolve()
    if not base.is_dir():
        return []
    projects = []
    for entry in base.iterdir():
        if not entry.is_dir():
            continue
        project = entry / "project.json"
        if not project.is_file():
            continue
        try:
            modified = project.stat().st_mtime
        except OSError:
            continue
        projects.append((modified, entry))
    projects.sort(key=lambda item: item[0], reverse=True)
    return [{"path": str(entry), "name": entry.name, "modified": modified}
            for modified, entry in projects[:20]]


def open_project(path):
    """Parse a project archive and build its scene. Returns the live mapping and diagnostics."""
    with _lock:
        global _project
        if _project is not None:
            raise BridgeError("CONFLICT", "A project is already open")
        parsed = _parse(path)
        built = _build(parsed)
        _project = {"root": parsed["project_root"], "parsed": parsed, **built}
        return {
            "project_path": parsed["project_root"],
            "name": parsed.get("project", {}).get("name") or parsed["scene"]["name"],
            "scene": built["scene"],
            "actors": built["actors"],
            "cameras": built["cameras"],
            "active_camera": built["active"],
            "diagnostics": parsed.get("diagnostics", []),
        }


def import_scene(path):
    """Load a Mitsuba / PBRT / snapshot pick as a new editable scene."""
    with _lock:
        _log.info("event=project.import.begin path=%s", path)
        try:
            parsed = parse_archive(str(Path(path).expanduser()))
        except ArchiveParseError as error:
            raise BridgeError("PROJECT_OPEN_FAILED", str(error)) from error
        except (OSError, ValueError) as error:
            raise BridgeError("INVALID_PROJECT_PATH", str(error)) from error
        _log.info("event=project.import.parsed type=%s actors=%d read_only=%s",
                  parsed.get("archive_type", ""), len((parsed.get("scene") or {}).get("actors") or []),
                  bool(parsed.get("read_only")))
        if not parsed.get("read_only"):
            raise BridgeError("INVALID_ARGUMENT", "Use open_project for a project archive")
        built = _build(parsed)
        return {
            "source_path": parsed.get("source_path", str(path)),
            "archive_type": parsed.get("archive_type", ""),
            "scene": built["scene"],
            "actors": built["actors"],
            "cameras": built["cameras"],
            "active_camera": built["active"],
            "diagnostics": parsed.get("diagnostics", []),
        }


def _model_sources(root, source):
    # Legacy models can live directly in assets/. Prune generated output before
    # descending so even a previously expanded store is never enumerated.
    index, store, _ = asset_store.asset_layout(root)
    files = [source]
    pending = [source.parent]
    while pending:
        folder = pending.pop()
        for item in folder.iterdir():
            if item in (source, index, store):
                continue
            if item.is_dir():
                if folder == root and item.name.startswith(".asset-stage-"):
                    continue
                # Don't follow directory links or Windows junctions back into the store.
                if item.resolve() == item:
                    pending.append(item)
            elif item.is_file():
                if item.is_symlink():
                    target = item.resolve()
                    if target == index or target.is_relative_to(store):
                        continue
                files.append(item)
    return [{"relative": item.relative_to(source.parent).as_posix(), "source": str(item)}
            for item in sorted(files, key=lambda item: (item != source, item.as_posix()))]


def persist_asset_routes(project_root, actors):
    """Copy every referenced model into the project's content-addressed asset store.

    The portable format only accepts routes under ``assets/objects`` that are listed in
    ``assets/index.json``. Imported models arrive as absolute paths, and legacy projects
    reference files outside the store; both are staged as a model bundle here so a save
    produces a self-contained, portable scene.
    """
    root = Path(project_root).resolve()
    manifest = asset_store._read_manifest(root, allow_missing=True)
    published = {}
    before = len(manifest["bundles"])
    listed = {entry["path"] for bundle in manifest["bundles"]
              for entry in bundle.get("files", [])}
    for actor in actors:
        route = str(actor.get("route") or "")
        if not route:
            continue
        source = (root / route).resolve()
        if source in published:
            actor["route"] = published[source]
            continue
        if not source.is_file():
            continue
        relative = source.relative_to(root).as_posix() if source.is_relative_to(root) else ""
        if relative.startswith("assets/objects/") and relative in listed:
            actor["route"] = relative
            continue
        try:
            sources = _model_sources(root, source)
            bundle = asset_store._stage_bundle(root, manifest, "Models", sources, [])
        except (OSError, ValueError) as error:
            raise BridgeError("SAVE_FAILED", f"cannot publish asset {source}: {error}") from error
        actor["route"] = published[source] = bundle["main"]
        listed.update(entry["path"] for entry in bundle.get("files", []))
    if len(manifest["bundles"]) != before:
        asset_store._publish(root, manifest)
    return actors


def save_project(*, metadata=None):
    """Write the live scene back into the project that is open."""
    with _lock:
        project = _require_project()
        try:
            reads = native.read_consistent(lambda: live.scene_reads(project["world"]))
        except (ReferenceError, RuntimeError, ValueError) as error:
            raise BridgeError("SERVICE_FAILED", f"reading scene for save failed: {error}") from error
        state = live.save_state(project["parsed"], reads, project["cameras"])
        state["actors"] = persist_asset_routes(project["root"], state.get("actors") or [])
        try:
            written = save_scene({"project_path": project["root"], "scene": state,
                                  "metadata": metadata})
        except (ArchiveParseError, OSError, ValueError) as error:
            raise BridgeError("SAVE_FAILED", str(error)) from error
        project["parsed"] = parse_archive(project["root"])
        from editor import operations as editor_operations
        editor_operations.record(operation_session(), "project", "save", {"documentId": project["scene"]})
        return written


def close_project():
    """Destroy the scene this service owns and forget the project."""
    with _lock:
        global _project
        if _project is None:
            return
        try:
            _project["world"].destroy()
        except (ReferenceError, RuntimeError, ValueError) as error:
            raise BridgeError("SERVICE_FAILED", f"closing scene failed: {error}") from error
        if _before_close is not None:
            _before_close()
        _project = None


def _animation_default(actor):
    animation = actor.get("animation") or {}
    return {
        "clip": str(animation.get("clip") or ""),
        "loop": bool(animation.get("loop", True)),
        "speed": float(animation.get("speed", 1.0)),
    }


def _animation_actor(payload):
    project = _require_project()
    scene = payload.get("scene")
    if scene is not None and scene_key(scene) is None:
        raise BridgeError("PROJECT_CONTEXT_CHANGED", "Scene does not belong to the open project")
    guid = str(payload.get("actor_guid") or "")
    actor = next((item for item in project["parsed"]["scene"].get("actors") or []
                  if item.get("actor_guid") == guid), None)
    if actor is None:
        raise BridgeError("ACTOR_NOT_FOUND", f"Unknown actor: {guid}")
    return actor


def actor_animation_get(payload):
    with _lock:
        return _animation_default(_animation_actor(payload))


def actor_animation_set(payload):
    with _lock:
        actor = _animation_actor(payload)
        from editor import leases as editor_leases
        context = operation_session()
        live_actor = next((a for a in _project["world"].actors if a.guid == actor["actor_guid"]), None)
        if live_actor is None:
            raise BridgeError("CONFLICT", "动画目标已被移除")
        editor_leases.check_animation(context, live_actor.id, payload.get("leaseId"))
        clip = str(payload.get("clip") or "").strip()
        loop = bool(payload.get("loop", True))
        try:
            speed = float(payload.get("speed", 1.0))
        except (TypeError, ValueError) as error:
            raise BridgeError("INVALID_ARGUMENT", "Animation speed must be a number") from error
        if not math.isfinite(speed) or speed < 0:
            raise BridgeError("INVALID_ARGUMENT", "Animation speed must be non-negative")
        if clip:
            actor["animation"] = {"clip": clip, "loop": loop, "speed": speed}
        else:
            actor.pop("animation", None)
        return _animation_default(actor)


def poll_animations():
    """Apply authored default animations once each actor's clip player is ready."""
    with _lock:
        project = _project
        if project is None:
            return
        pending = project.get("pending_animations") or []
        if not pending:
            return
        remaining = []
        for item in pending:
            actor = item["actor"]
            try:
                status = actor.animation.load_status
            except Exception:
                # The actor or scene was removed while the asset was still loading.
                continue
            if status in ("", "none", "loading"):
                remaining.append(item)
                continue
            if status != "ready":
                _log.warning("event=project.animation_not_ready actor=%s status=%s",
                             item.get("guid", ""), status)
                continue
            try:
                actor.play_animation(item["clip"], 0.2)
                actor.set_animation_loop(bool(item["loop"]))
                actor.set_animation_speed(float(item["speed"]))
            except Exception as error:
                _log.warning("event=project.animation_apply_failed actor=%s clip=%s detail=%s",
                             item.get("guid", ""), item["clip"], error)
                continue
            _log.info("event=project.animation_applied actor=%s clip=%s",
                      item.get("guid", ""), item["clip"])
        if remaining:
            project["pending_animations"] = remaining
        else:
            project.pop("pending_animations", None)


def current():
    """What is open right now, or ``None``."""
    with _lock:
        if _project is None:
            return None
        return {"project_path": _project["root"],
                "name": _project["parsed"].get("project", {}).get("name")
                or _project["parsed"]["scene"]["name"],
                "scene": _project["scene"], "active_camera": _project["active"]}


@contextmanager
def project_access():
    """Prevent a project switch during a document read/compare/write on an MCP thread."""
    with _lock:
        yield


class OperationSession(NamedTuple):
    token: str
    root: Path
    scene_handle: int
    scene_id: str | None


def operation_session() -> OperationSession | None:
    """Pin delayed editor requests to this open instance, even after reopening the same path."""
    from uuid import uuid4
    with _lock:
        if _project is None:
            return None
        if "operation_session" not in _project:
            _project["operation_session"] = uuid4().hex
        scene_id = _project.get("parsed", {}).get("scene", {}).get("id")
        return OperationSession(_project["operation_session"], Path(_project["root"]),
                                _project["scene"], scene_id)


def project_root():
    """The open project's root directory, or ``None`` when nothing is open."""
    with _lock:
        return None if _project is None else _project["root"]


def scene_key(bridge_scene):
    """The project scene id a live bridge scene handle belongs to, or ``None``.

    Blueprint documents are keyed by the project's stable scene id, never by the
    bridge's per-process handle: the handle is an index that moves between sessions.
    """
    with _lock:
        if _project is None or _project["scene"] != bridge_scene:
            return None
        return _project["parsed"]["scene"]["id"]


signals.register("project.open", lambda payload: open_project(payload["path"]))
signals.register("project.create", lambda payload: create_project(payload))
def _startup_project(payload):
    # Consume once, so returning to the start page does not reopen a closed project.
    active = current()
    if not active and payload.get("startup"):
        path = os.environ.pop("CORONA_CLI_PROJECT", "")
        if path:
            return {"startupPath": path}
    return active


signals.register("project.current", _startup_project)
signals.register("project.recent", lambda payload: recent_projects(payload))
signals.register("project.save", lambda payload: save_project(metadata=payload.get("metadata")))
signals.register("project.import", lambda payload: import_scene(payload["path"]))
signals.register("project.close", lambda payload: (close_project(), {"closed": True})[1])
signals.register("project.actor_animation_get", actor_animation_get)
signals.register("project.actor_animation_set", actor_animation_set)
