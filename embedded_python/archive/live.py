"""The two conversions between a parsed scene and the scene SDK.

Forward (`actor_desc` / `camera_desc` / `environment_desc`) turns a parsed archive into the
argument shapes the dynamic registry takes. Backward (`save_state`) turns what the SDK reports
about the live scene back into the shape `archive.writer.save_scene` writes.

Everything here is pure: no bridge, no engine, no files.
"""
from __future__ import annotations

import math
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


#: `ModelImportOptions::cache_key()` bits (include/corona/resource/model_import_options.h).
#: `scene_geometry` is the one that matters here: it keeps the authored coordinates instead of
#: the editor's normalizing import, which is what an external scene already carries.
_IMPORT_FLAGS = {"scene_geometry": 1, "flip_uvs": 2, "flip_normals": 4, "face_normals": 8}


def _import_flags(actor):
    options = actor.get("import_options") or {}
    flags = 0
    for name, bit in _IMPORT_FLAGS.items():
        if options.get(name):
            flags |= bit
    return flags


def _slot(value):
    """Lower one appearance expression into a `MaterialSlot`, or None when unexpressible."""
    if isinstance(value, bool) or value is None:
        return None
    if isinstance(value, (int, float)):
        number = float(value)
        return {"constant": [number, number, number]}
    if isinstance(value, list):
        if len(value) == 3 and all(isinstance(v, (int, float)) and not isinstance(v, bool)
                                   for v in value):
            return {"constant": [float(v) for v in value]}
        return None
    if not isinstance(value, dict):
        return None
    kind = value.get("kind")
    if kind == "image":
        return {"texture": {"path": str(value.get("path", "")),
                            "encoding": str(value.get("encoding", "srgb"))}}
    if kind == "sqrt":
        inner = value.get("a")
        slot = _slot(inner)
        if slot is not None and "texture" in slot:
            slot["texture_sqrt"] = True
            return slot
        # sqrt of a constant folds here; the renderer never sees it.
        if isinstance(inner, (int, float)) and not isinstance(inner, bool):
            root = math.sqrt(max(0.0, float(inner)))
            return {"constant": [root, root, root]}
        if isinstance(inner, list) and len(inner) == 3:
            return {"constant": [math.sqrt(max(0.0, float(v))) for v in inner]}
        return None
    if kind == "multiply":
        left, right = _slot(value.get("a")), _slot(value.get("b"))
        if left and right:
            for texture_side, constant_side in ((left, right), (right, left)):
                if "texture" in texture_side and "constant" in constant_side:
                    tint = constant_side["constant"]
                    if all(abs(float(v) - 1.0) < 1e-6 for v in tint):
                        # A white tint is a no-op; dropping it keeps the slot a plain image
                        # node, which is the only composite-free shape the renderer validates.
                        return {"texture": texture_side["texture"]}
                    return {"texture": texture_side["texture"], "constant": tint}
    if kind == "mix":
        # A blend of two sources has no single typed shape here. Two cases stay honest:
        # the same texture on both sides (a diffusetransmission material often does exactly
        # that), or one side that is simply absent.
        left, right = _slot(value.get("a")), _slot(value.get("b"))
        if left and right:
            if "texture" in left and left.get("texture") == right.get("texture"):
                return left
            weight = value.get("weight")
            chosen = float(weight) if isinstance(weight, (int, float)) else 0.5
            return right if chosen >= 0.5 else left
        return left or right
    return None


_SLOT_KEYS = ("base_color", "roughness", "metallic", "transmission", "coat",
              "coat_roughness", "emission")


def appearance_desc(actor):
    """The source material of one actor as the SDK's typed `PrincipledDesc`, or None.

    Only `image` / `multiply` / `sqrt` survive; anything else (two-texture mixes, checkerboards)
    is dropped instead of being baked into a wrong constant.
    """
    principled = (actor.get("material") or {}).get("principled")
    if not isinstance(principled, dict):
        return None
    desc = {"material": "*", "two_sided": bool(principled.get("two_sided", False))}
    for key in _SLOT_KEYS:
        if key not in principled:
            continue
        slot = _slot(principled[key])
        if slot is None:
            # Two-texture mixes and checkerboards have no typed shape here; dropping the slot
            # keeps the renderer's default instead of baking a wrong constant.
            continue
        desc[key] = slot
    normal = principled.get("normal")
    if isinstance(normal, dict) and normal.get("kind") == "image":
        desc["normal"] = {"path": str(normal.get("path", "")),
                          "encoding": str(normal.get("encoding", "srgb"))}
    # A description that carries no slot has nothing the renderer could use.
    return desc if len(desc) > 2 else None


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
        geometry = {"model": route}
        # Without these bits the engine runs its editor import, which normalizes the mesh onto
        # the origin; an external scene's vertices are already in world space.
        flags = _import_flags(actor)
        if flags:
            geometry["import_flags"] = flags
        desc["geometry"] = geometry
    body = (actor.get("mechanics") or {}).get("body_type")
    if body:
        # The SDK has no kinematic body; the closest authored state is a dynamic one.
        desc["mechanics"] = {"body": "dynamic" if body == "kinematic" else body}
    appearance = appearance_desc(actor)
    if appearance is not None:
        desc["appearance"] = appearance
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

