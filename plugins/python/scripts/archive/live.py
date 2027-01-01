"""The two conversions between a parsed scene and the scene SDK.

Forward (`actor_desc` / `camera_desc` / `environment_desc`) turns a parsed archive into the
records used to populate reflected SDK descriptors. Backward (`save_state`) turns what the SDK reports
about the live scene back into the shape `archive.writer.save_scene` writes.

Everything here is pure: no bridge, no engine, no files.
"""
from __future__ import annotations

import enum
import math
import os
from typing import get_args, get_origin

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
    specular = source.get("specular")
    if isinstance(specular, (int, float)) and not isinstance(specular, bool):
        override["specular_factor"] = float(specular)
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


_IMPORT_FLAGS = {"scene_geometry": 1, "flip_uvs": 2, "flip_normals": 4, "face_normals": 8}


def _import_flags(actor):
    options = actor.get("import_options")
    if options:
        flags = 0
        for name, bit in _IMPORT_FLAGS.items():
            if options.get(name):
                flags |= bit
        return flags
    value = actor.get("import_flags", 0)
    return value if isinstance(value, int) and not isinstance(value, bool) else 0


def _texture(value):
    texture = {"path": str(value.get("path", "")), "encoding": str(value.get("encoding", "srgb"))}
    for key in ("uv", "wrap", "filter"):
        if key in value:
            texture[key] = value[key]
    return texture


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
        return {"texture": _texture(value)}
    if kind == "sqrt":
        inner = value.get("a")
        slot = _slot(inner)
        if slot is not None and "texture" in slot:
            slot["texture_sqrt"] = True
            return slot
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
                        return {"texture": texture_side["texture"]}
                    return {"texture": texture_side["texture"], "constant": tint}
    if kind == "mix":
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
            continue
        desc[key] = slot
    normal = principled.get("normal")
    if isinstance(normal, dict) and normal.get("kind") == "image":
        desc["normal"] = _texture(normal)
    return desc if len(desc) > 2 else None


def actor_desc(actor, project_root):
    """`ActorDesc` fields for one parsed actor. External scenes pass an absolute `route`."""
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
        flags = _import_flags(actor)
        if flags:
            geometry["import_flags"] = flags
        scale = float(actor.get("import_scale", 1.0))
        if abs(scale - 1.0) > 1e-9:
            geometry["scale"] = scale
        desc["geometry"] = geometry
    body = (actor.get("mechanics") or {}).get("body_type")
    mechanics = {}
    if body:
        mechanics["body"] = body
        for key in ("mass", "restitution", "damping"):
            value = (actor.get("mechanics") or {}).get(key)
            if isinstance(value, (int, float)) and not isinstance(value, bool):
                mechanics[key] = float(value)
        for key in ("lock_linear", "lock_angular"):
            value = (actor.get("mechanics") or {}).get(key)
            if isinstance(value, list) and len(value) == 3:
                mechanics[key] = [bool(item) for item in value]
    if mechanics:
        desc["mechanics"] = mechanics
    appearance = appearance_desc(actor)
    if appearance is not None:
        desc["appearance"] = appearance
    return desc


def camera_desc(camera):
    """`CameraDesc` fields for one parsed camera row."""
    desc = {
        "pose": {
            "position": list(camera.get("position") or [0.0, 0.0, -5.0]),
            "forward": list(camera.get("forward") or [0.0, 0.0, 1.0]),
            "world_up": list(camera.get("world_up") or [0.0, 1.0, 0.0]),
            "fov": float(camera.get("fov", 45.0)),
        }
    }
    view = camera.get("view") or {}
    if view:
        desc["view"] = {
            "open": bool(view.get("open", True)),
            "width": int(view.get("width", 1280)),
            "height": int(view.get("height", 720)),
        }
    projection = camera.get("projection") or {}
    if not projection and "projection_x_sign" in camera:
        # External cameras keep handedness and clipping planes alongside the pose.
        projection = {"mirrored": float(camera["projection_x_sign"]) < 0,
                      "near_plane": camera.get("near_plane", 0.01),
                      "far_plane": camera.get("far_plane", 10000.0)}
    if projection:
        desc["projection"] = {
            "near_plane": float(projection.get("near_plane", 0.1)),
            "far_plane": float(projection.get("far_plane", 1000.0)),
            "mirrored": bool(projection.get("mirrored", False)),
        }
    return desc


def camera_vision(camera):
    """Vision/denoiser override for one camera, or None when the archive authored none."""
    vision = camera.get("vision") or {}
    return dict(vision) if vision else None


def environment_desc(scene):
    """`EnvironmentDesc` fields for a parsed scene; empty when the archive authored nothing."""
    environment = scene.get("environment") or {}
    desc = {}
    # Keep the parser's expression, absolute image path and row-major light
    # transform intact. Vision performs the projection and axis conversion.
    lighting = environment.get("authored_lighting")
    if isinstance(lighting, dict):
        if lighting.get("directionals") or lighting.get("environments"):
            desc["authored_lighting"] = lighting
        if environment.get("sun_enabled") is False:
            desc["sun_intensity"] = 0.0
        desc["sky_intensity"] = 0.0
    if environment.get("sun_direction"):
        desc["sun_direction"] = list(environment["sun_direction"])
    for key in ("sun_intensity", "sky_intensity", "floor_y", "floor_restitution", "fixed_dt"):
        if key in environment:
            desc[key] = float(environment[key])
    if environment.get("gravity"):
        desc["gravity"] = list(environment["gravity"])
    return desc


def _geometry(transform):
    transform = transform or {}
    return {
        "position": list(transform.get("position") or [0.0, 0.0, 0.0]),
        "rotation": [transform.get("rotation", {}).get(axis, 0.0) for axis in ("pitch", "yaw", "roll")],
        "scale": list(transform.get("scale") or [1.0, 1.0, 1.0]),
    }


def sdk_descriptor(sdk, descriptor, data):
    """Populate a native descriptor from archive data, keeping SDK defaults for absent fields."""
    factories = {
        sdk.GeometryDesc: sdk.geometry_desc,
        sdk.MechanicsDesc: sdk.mechanics_desc, sdk.Material: sdk.material,
        sdk.PrincipledDesc: sdk.principled_desc, sdk.MaterialSlot: sdk.material_slot,
        sdk.MaterialTexture: sdk.material_texture,
    }

    def convert(cls, value, current=None):
        if value is None:
            return None
        if get_origin(cls) is list:
            element, = get_args(cls)
            return [convert(element, item) for item in value]
        if type(None) in get_args(cls):
            cls, = (item for item in get_args(cls) if item is not type(None))
        if cls in (sdk.Vec3, sdk.Color):
            size = 3 if cls is sdk.Vec3 else 4
            if len(value) != size:
                raise ValueError(f"Expected {size} components for {cls.__name__}")
            return (sdk.vec3 if size == 3 else sdk.color)(*value)
        if cls is sdk.BodyType:
            return cls[value.capitalize()]
        if not isinstance(value, dict):
            return value
        obj = current if current is not None else factories[cls]()
        for key, field in value.items():
            annotation = cls.__annotations__.get(key)
            if annotation is None or field is None:
                continue  # Additional archive metadata is not a descriptor field.
            nested = getattr(obj, key) if isinstance(field, dict) else None
            setattr(obj, key, convert(annotation, field, nested))
        return obj

    return convert(type(descriptor), data, descriptor)


def reflected_value(value):
    """Project a reflected value into the archive's scalar, array and record types."""
    if isinstance(value, enum.Enum):
        return value.name.lower()
    if isinstance(value, list):
        return [reflected_value(item) for item in value]
    cls = type(value)
    info = getattr(cls, "__reflection__", None)
    if not info or info["kind"] != "structure":
        return value
    if info["name"] == "Vec3":
        return [value.x, value.y, value.z]
    if info["name"] == "Color":
        return [value.r, value.g, value.b, value.a]
    # Null material overrides inherit from the asset. Preserve zero and false.
    return {name: reflected_value(item) for name in cls.__annotations__
            if (item := getattr(value, name)) is not None}


def scene_reads(scene):
    """Read only the object properties needed by the archive writer."""
    actors = []
    for actor in scene.actors:
        row = {"guid": actor.guid, "name": actor.name, "route": actor.model_path,
               "visible": actor.visible, "transform": reflected_value(actor.transform),
               "materials": reflected_value(actor.materials)}
        if actor.has_body:
            row["mechanics"] = reflected_value(actor.mechanics)
        actors.append(row)
    cameras = [{"id": camera.id, "pose": reflected_value(camera.pose),
                "view": reflected_value(camera.view), "projection": reflected_value(camera.projection),
                "vision": reflected_value(camera.vision)} for camera in scene.cameras]
    active = scene.active_camera
    return {
        "environment": reflected_value(scene.environment),
        "active_camera": active.id if active is not None else None,
        "scene": {"name": scene.name, "enabled": scene.enabled, "simulation": scene.simulation_enabled},
        "actors": actors,
        "cameras": cameras,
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
        source_mechanics = source.get("mechanics") or {}
        mechanics = {}
        if live_actor.get("has_body") or "mechanics" in live_actor:
            live_mechanics = live_actor.get("mechanics") or {}
            body = live_mechanics.get("body") or source_mechanics.get("body_type")
            if body:
                mechanics["body_type"] = body
            for key in ("mass", "restitution", "damping"):
                value = live_mechanics.get(key, source_mechanics.get(key))
                if isinstance(value, (int, float)) and not isinstance(value, bool):
                    mechanics[key] = float(value)
            for key in ("lock_linear", "lock_angular"):
                value = live_mechanics.get(key, source_mechanics.get(key))
                if isinstance(value, list) and len(value) == 3:
                    mechanics[key] = [bool(item) for item in value]
        actor_row = {
            "actor_guid": guid,
            "name": live_actor.get("name") or source.get("name", ""),
            "route": live_actor.get("route") or source.get("route", ""),
            "import_flags": int(source.get("import_flags", 0) or 0),
            "import_scale": float(source.get("import_scale", 1.0)),
            "geometry": _geometry(live_actor.get("transform")),
            "visible": bool(live_actor.get("visible", source.get("visible", True))),
            "material": {"overrides": live_actor.get("materials") or _materials(source)},
            "mechanics": mechanics,
        }
        animation = dict(source.get("animation") or {})
        if animation:
            actor_row["animation"] = animation
        actors.append(actor_row)

    archive_ids = {entry["camera"]: entry["id"] for entry in (cameras or [])}
    source_cameras = {camera["id"]: camera for camera in scene["cameras"]}
    rows = []
    for entry in reads.get("cameras", []):
        pose = entry.get("pose") or {}
        archive_id = archive_ids.get(entry.get("id"), f'{scene["route"]}#camera{len(rows)}')
        source = source_cameras.get(archive_id, {})
        rows.append({
            "id": archive_id,
            "position": list(pose.get("position") or [0.0, 0.0, -5.0]),
            "forward": list(pose.get("forward") or [0.0, 0.0, 1.0]),
            "world_up": list(pose.get("world_up") or [0.0, 1.0, 0.0]),
            "fov": float(pose.get("fov", 45.0)),
            "view": dict(entry.get("view") or source.get("view") or {}),
            "projection": dict(entry.get("projection") or source.get("projection") or {}),
            "vision": dict(entry.get("vision") or source.get("vision") or {}),
        })
    active = archive_ids.get(reads.get("active_camera"), scene["active_camera_id"])
    if active not in {row["id"] for row in rows}:
        active = rows[0]["id"] if rows else scene["active_camera_id"]

    environment = scene.get("environment") or {}
    live_environment = reads.get("environment") or {}
    environment_out = {}
    for key, default in (
        ("sun_direction", [1.0, 1.0, 1.0]),
        ("sun_intensity", 200.0),
        ("sky_intensity", 300.0),
        ("gravity", [0.0, -9.8, 0.0]),
        ("floor_y", 0.0),
        ("floor_restitution", 0.6),
        ("fixed_dt", 1.0 / 60.0),
    ):
        value = live_environment.get(key, environment.get(key, default))
        environment_out[key] = list(value) if key in ("sun_direction", "gravity") else float(value)
    live_scene = reads.get("scene") or {}
    return {
        "id": scene.get("route"),
        "name": live_scene.get("name") or scene.get("name", ""),
        "enabled": bool(live_scene.get("enabled", scene.get("enabled", True))),
        "simulation": bool(live_scene.get("simulation", scene.get("simulation", False))),
        "actors": actors,
        "cameras": rows,
        "active_camera_id": active,
        "environment": environment_out,
    }

