"""Write live editor values into a portable scene without touching unrelated files.

The archive mirrors the scene SDK: an actor row is `ActorDesc`, a camera row is
`CameraDesc::pose`, and `[sun]` / `[physics]` are `EnvironmentDesc`. Nothing else is written,
so there is no field table to keep in sync and no unknown key to reject -- if the SDK cannot
express it, it does not belong in the file.
"""

import json
from pathlib import Path

from .parser import _actor_fields, _resolve_source
from .portable import recover_scene, validate_assets, write_ini_sections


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
        section[f"{key}.visible"] = _value(actor["visible"])
        section[f"{key}.material.overrides"] = _value(actor["material"]["overrides"])
        mechanics = actor.get("mechanics") or {}
        if not mechanics and actor.get("body_type"):
            mechanics = {"body_type": actor["body_type"]}
        for field in ("body_type", "mass", "restitution", "damping",
                      "lock_linear", "lock_angular"):
            if field in mechanics:
                section[f"{key}.mechanics.{field}"] = _value(mechanics[field])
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


def _sun_section(sun):
    section = {"sun_direction": _vector(sun["direction"])}
    for field in ("sun_intensity", "sky_intensity"):
        if field in sun:
            section[field] = format(float(sun[field]), ".9g")
    return section


def _scene_section(name, enabled, simulation):
    return {"name": name, "enabled": _value(enabled), "simulation": _value(simulation)}


def _physics_section(physics):
    section = {}
    for key in ("gravity", "floor_y", "floor_restitution", "fixed_dt"):
        if key in physics:
            value = physics[key]
            section[key] = _vector(value) if key == "gravity" else format(float(value), ".6f")
    return section


def save_scene(request):
    root = Path(request["project_path"]).resolve(strict=True)
    path = root / "scene.ini"
    state = request["scene"]
    if state["id"] != path.name or path.is_symlink():
        raise ValueError("Only the active portable scene.ini can be saved")
    recover_scene(root)
    _, original = _resolve_source(root)
    updates = {"actors": _actor_section(state["actors"],
                                        original["actors"] if "actors" in original else {})}
    if not request.get("actors_only"):
        updates["sun"] = _sun_section(state["sun"])
        # Environment values are always SDK-expressible; write the full set so a project
        # created in the editor and saved once can be reopened with the same lighting/floor.
        updates["physics"] = _physics_section(state.get("physics", {}))
        updates["camera"] = _camera_section(state)
        name = (request.get("metadata") or {}).get("name") or state.get("name")
        if not name and original.has_section("scene"):
            name = original.get("scene", "name", fallback="")
        updates["scene"] = _scene_section(
            name or "",
            bool(state.get("enabled", True)),
            bool(state.get("simulation", False)),
        )
        # Sections the scene SDK cannot express: a full save drops them instead of carrying
        # dead text. An actors-only save leaves the rest of the file alone.
        for section in ("terrain", "scripts", "world", "multiplayer", "grid", "media"):
            if original.has_section(section):
                updates[section] = None
    replace_sections(path, original, updates)
    return {"ok": True, "status": "success", "filepath": str(path)}


def replace_sections(path, original, updates):
    for name, fields in updates.items():
        if fields is None:
            original.remove_section(name)
            continue
        # These sections are ours end to end: a save replaces them, it does not merge into
        # them. That is what keeps a key the format no longer has out of the next save.
        if name in {"actors", "camera", "sun", "physics", "scene", "media"}:
            original.remove_section(name)
        if not original.has_section(name):
            original.add_section(name)
        for key, value in fields.items():
            original.set(name, key, _value(value).replace("%", "%%"))
    validate_assets(path.parent, {s: dict(original[s]) for s in original.sections()}, verify_hashes=False)

    write_ini_sections(path, original, updates)
