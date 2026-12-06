"""The two conversions between a parsed scene and the scene SDK.

Forward (`actor_desc` / `camera_desc` / `environment_desc`) turns a parsed archive into the
argument shapes the dynamic registry takes. Backward (`save_state`) turns what the SDK reports
about the live scene back into the shape `archive.writer.save_scene` writes.

Everything here is pure: no bridge, no engine, no files.
"""
from __future__ import annotations

import os

#: Fields of the SDK's `MaterialOverride` that a Principled import value can fill directly.
_PRINCIPLED_KEYS = ("metallic", "roughness", "ior", "transmission", "anisotropic")


def _euler(values):
    """Archive rotation is `[x, y, z]`; the SDK names them pitch/yaw/roll."""
    x, y, z = (list(values) + [0.0, 0.0, 0.0])[:3]
    return {"pitch": x, "yaw": y, "roll": z}


def _absolute(route, project_root):
    if not route:
        return ""
    return route if os.path.isabs(route) else os.path.join(project_root, route)


def _override(source):
    """A Principled import value as one sparse whole-material override, best effort.

    Textured values arrive as expression dicts; the SDK has no slot for them, so those keys are
    dropped rather than baked into a wrong number.
    """
    override = {"name": "*"}
    base = source.get("base_color")
    if isinstance(base, list) and len(base) == 3:
        override["base_color"] = [*base, 1.0]
    emissive = source.get("emission")
    if isinstance(emissive, list) and len(emissive) == 3:
        override["emissive"] = list(emissive)
    for key in _PRINCIPLED_KEYS:
        value = source.get(key)
        if isinstance(value, (int, float)) and not isinstance(value, bool):
            override[key] = float(value)
    coat = source.get("coat")
    if isinstance(coat, (int, float)) and not isinstance(coat, bool):
        override["clearcoat"] = float(coat)
    coat_roughness = source.get("coat_roughness")
    if isinstance(coat_roughness, (int, float)) and not isinstance(coat_roughness, bool):
        override["clearcoat_roughness"] = float(coat_roughness)
    return override if len(override) > 1 else None


def _materials(actor):
    material = actor.get("material") or {}
    overrides = material.get("overrides") or []
    if overrides:
        return list(overrides)
    principled = material.get("principled")
    if isinstance(principled, dict):
        override = _override(principled)
        if override is not None:
            return [override]
    return []


def actor_desc(actor, project_root):
    """`ActorDesc` JSON for one parsed actor. External scenes pass an absolute `route`."""
    transform = actor.get("transform") or {}
    desc = {
        "name": actor.get("name", ""),
        "guid": actor.get("actor_guid", ""),
        "transform": {
            "position": list(transform.get("position") or [0.0, 0.0, 0.0]),
            "rotation": _euler(transform.get("rotation") or []),
            "scale": list(transform.get("scale") or [1.0, 1.0, 1.0]),
        },
        "visible": bool(actor.get("visible", True)),
        "materials": _materials(actor),
    }
    route = _absolute(actor.get("route", ""), project_root)
    if route:
        desc["geometry"] = {"model": route}
    body = (actor.get("mechanics") or {}).get("body_type")
    if body:
        # The SDK has no kinematic body; the closest authored state is a dynamic one.
        desc["mechanics"] = {"body": "dynamic" if body == "kinematic" else body}
    return desc


def camera_desc(camera):
    """`CameraDesc` JSON for one parsed camera row."""
    return {
        "pose": {
            "position": list(camera.get("position") or [0.0, 0.0, -5.0]),
            "forward": list(camera.get("forward") or [0.0, 0.0, 1.0]),
            "world_up": list(camera.get("world_up") or [0.0, 1.0, 0.0]),
            "fov": float(camera.get("fov", 45.0)),
        }
    }


def environment_desc(scene):
    """`EnvironmentDesc` JSON for a parsed scene; empty when the archive authored nothing."""
    environment = scene.get("environment") or {}
    desc = {}
    if environment.get("sun_direction"):
        desc["sun_direction"] = list(environment["sun_direction"])
    for key, value in (environment.get("physics") or {}).items():
        desc[key] = list(value) if key == "gravity" else float(value)
    return desc


def _geometry(transform):
    transform = transform or {}
    return {
        "position": list(transform.get("position") or [0.0, 0.0, 0.0]),
        "rotation": [transform.get("rotation", {}).get(axis, 0.0) for axis in ("pitch", "yaw", "roll")],
        "scale": list(transform.get("scale") or [1.0, 1.0, 1.0]),
    }


def save_state(parsed, reads, cameras=None):
    """The write-side state for `save_scene`, built from live reads plus the parsed base.

    `cameras` maps a bridge camera handle to the archive camera id (`[{"id", "camera"}]`); the
    SDK has no camera identity of its own, so the caller owns that mapping.
    """
    scene = parsed["scene"]
    base = {actor["actor_guid"]: actor for actor in scene["actors"]}
    live_actors = {actor.get("guid", ""): actor for actor in reads.get("actors", [])}

    actors = []
    for guid, live_actor in live_actors.items():
        source = base.get(guid, {})
        actors.append({
            "actor_guid": guid,
            "name": live_actor.get("name") or source.get("name", ""),
            "route": source.get("route", ""),
            "geometry": _geometry(live_actor.get("transform")),
            "visible": bool(live_actor.get("visible", source.get("visible", True))),
            "material": {"overrides": live_actor.get("materials") or _materials(source)},
            "body_type": (source.get("mechanics") or {}).get("body_type", ""),
        })

    archive_ids = {entry["camera"]: entry["id"] for entry in (cameras or [])}
    rows = []
    for entry in reads.get("cameras", []):
        pose = entry.get("pose") or {}
        rows.append({
            "id": archive_ids.get(entry.get("id"), f'{scene["route"]}#camera{len(rows)}'),
            "position": list(pose.get("position") or [0.0, 0.0, -5.0]),
            "forward": list(pose.get("forward") or [0.0, 0.0, 1.0]),
            "world_up": list(pose.get("world_up") or [0.0, 1.0, 0.0]),
            "fov": float(pose.get("fov", 45.0)),
        })
    active = archive_ids.get(reads.get("active_camera"), scene["active_camera_id"])
    if active not in {row["id"] for row in rows}:
        active = rows[0]["id"] if rows else scene["active_camera_id"]

    environment = scene.get("environment") or {}
    live_environment = reads.get("environment") or {}
    authored_physics = environment.get("physics") or {}
    return {
        "id": "scene.ini",
        "actors": actors,
        "cameras": rows,
        "active_camera_id": active,
        "sun": {"direction": list(live_environment.get("sun_direction")
                                  or environment.get("sun_direction")
                                  or [1.0, 1.0, 1.0])},
        "physics": {key: live_environment.get(key, value) for key, value in authored_physics.items()},
    }
