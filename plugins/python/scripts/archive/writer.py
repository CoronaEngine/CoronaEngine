"""Write live editor values into a portable scene without touching unrelated files.

The archive mirrors the scene SDK: an actor row is `ActorDesc`, a camera row is
`CameraDesc::pose`, and `[environment]` is `EnvironmentDesc`. Nothing else is written,
so there is no field table to keep in sync and no unknown key to reject -- if the SDK cannot
express it, it does not belong in the file.
"""

import json
from pathlib import Path

from .parser import _actor_fields


def _value(value):
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, (list, dict)):
        return json.dumps(value, ensure_ascii=False, separators=(",", ":"), allow_nan=False)
    return str(value)


def _vector(values):
    x, y, z = values
    return ", ".join(format(float(v), ".9g") for v in (x, y, z))


def _stable_keys(actors, original):
    """Keep an actor's existing section key so a save does not rename the whole block."""
    by_guid = {fields.get(key + ".actor_guid"): key for key, fields in original.items()
               if fields.get(key + ".actor_guid")}
    used = set()
    keys = []
    for index, actor in enumerate(actors):
        name = actor["name"]
        key = by_guid.get(actor["actor_guid"])
        if key is None:
            # Legacy rows have no GUID; keep the old key while the name still matches.
            key = next((k for k, f in original.items()
                        if not f.get(k + ".actor_guid") and f.get(k + ".name", k) == name), None)
        key = key or name
        if not key or any(c in key for c in ".=:\r\n[]#;") or key.casefold() in used:
            key = f"actor{index + 1}"
            while key.casefold() in used or key in original:
                key += "_"
        used.add(key.casefold())
        keys.append(key)
    return keys


def _actor_section(actors, original):
    section = {}
    for key, actor in zip(_stable_keys(actors, _actor_fields(original)), actors):
        section[f"{key}.actor_guid"] = _value(actor["actor_guid"])
        section[f"{key}.name"] = _value(actor["name"])
        section[f"{key}.route"] = _value(actor["route"])
        for axis in ("position", "rotation", "scale"):
            section[f"{key}.geometry.{axis}"] = _vector(actor["geometry"][axis])
        if actor.get("import_flags"):
            section[f"{key}.geometry.import_flags"] = _value(actor["import_flags"])
        if abs(float(actor.get("import_scale", 1.0)) - 1.0) > 1e-9:
            section[f"{key}.geometry.import_scale"] = format(
                float(actor["import_scale"]), ".9g")
        section[f"{key}.visible"] = _value(actor["visible"])
        section[f"{key}.material.overrides"] = _value(actor["material"]["overrides"])
        mechanics = actor.get("mechanics") or {}
        if not mechanics and actor.get("body_type"):
            mechanics = {"body_type": actor["body_type"]}
        for field in ("body_type", "mass", "restitution", "damping",
                      "lock_linear", "lock_angular"):
            if field in mechanics:
                section[f"{key}.mechanics.{field}"] = _value(mechanics[field])
        animation = actor.get("animation") or {}
        if animation.get("clip"):
            section[f"{key}.animation.clip"] = _value(animation["clip"])
            section[f"{key}.animation.loop"] = _value(bool(animation.get("loop", True)))
            section[f"{key}.animation.speed"] = format(float(animation.get("speed", 1.0)), ".9g")
    return section


def _camera_section(state):
    section = {"count": len(state["cameras"]), "active_id": state["active_camera_id"]}
    for index, camera in enumerate(state["cameras"]):
        section[f"camera{index}.id"] = _value(camera["id"])
        for axis in ("position", "forward", "world_up"):
            section[f"camera{index}.{axis}"] = _vector(camera[axis])
        section[f"camera{index}.fov"] = _value(camera["fov"])
        view = camera.get("view") or {}
        for field in ("open", "width", "height"):
            if field in view:
                section[f"camera{index}.view_{field}"] = _value(view[field])
        projection = camera.get("projection") or {}
        for field in ("near_plane", "far_plane"):
            if field in projection:
                section[f"camera{index}.{field}"] = _value(projection[field])
        if "mirrored" in projection:
            section[f"camera{index}.projection_mirrored"] = _value(projection["mirrored"])
        vision = camera.get("vision") or {}
        for field in ("render_mode", "denoiser", "denoise"):
            if field in vision:
                section[f"camera{index}.vision_{field}"] = _value(vision[field])
    return section


def _environment_section(environment):
    section = {"sun_direction": _vector(environment.get("sun_direction") or [1.0, 1.0, 1.0])}
    section["gravity"] = _vector(environment.get("gravity") or [0.0, -9.8, 0.0])
    for field, default in (("sun_intensity", 200.0), ("sky_intensity", 300.0),
                           ("floor_y", 0.0), ("floor_restitution", 0.6),
                           ("fixed_dt", 1.0 / 60.0)):
        section[field] = format(float(environment.get(field, default)), ".9g")
    return section


def _scene_section(name, enabled, simulation):
    return {"name": name, "enabled": _value(enabled), "simulation": _value(simulation)}


def save_scene(request):
    root = Path(request["project_path"]).resolve(strict=True)
    state = request["scene"]
    from .project_v2 import is_project, save_scene as save_project_v2

    if not is_project(root):
        raise ValueError("Only a v2 project.json project can be saved")
    return save_project_v2(root, state, request)
