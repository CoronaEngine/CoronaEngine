"""Translate MCP records and scene-local IDs to the generated Python SDK objects."""

from functools import wraps

from errors import BridgeError
from host import native


def _tool(fn):
    """Keep FastMCP's signature and the bridge error vocabulary intact."""
    @wraps(fn)
    def invoke(*args, **kwargs):
        try:
            return fn(*args, **kwargs)
        except BridgeError:
            raise
        except Exception as error:
            raise BridgeError("SERVICE_FAILED", f"{fn.__name__} failed: {error}") from error
    return invoke


def _scene(scene):
    return native.require().scene.get(scene)


def _resolve(objects, key, kind):
    # Look only in the requested scene. A prior tool call may have destroyed the object.
    for item in objects:
        if item.id == key:
            return item
    raise BridgeError("SERVICE_FAILED", f"unknown {kind} {key}")


def _actor(scene, actor):
    obj = _scene(scene).actor_by_id(actor)
    if obj is None:
        raise BridgeError("SERVICE_FAILED", f"unknown actor {actor}")
    return obj


def _camera(scene, camera):
    return _resolve(_scene(scene).cameras, camera, "camera")


def _vector(value):
    return [value.x, value.y, value.z]


def _bounds(value):
    return {"min": _vector(value.min), "max": _vector(value.max)}


def _scene_row(world):
    return {"id": world.id, "name": world.name, "enabled": world.enabled,
            "simulation": world.simulation_enabled}


def _actor_row(obj):
    transform = obj.transform
    rotation = transform.rotation
    return {"id": obj.id, "guid": obj.guid, "route": obj.model_path, "name": obj.name,
            "visible": obj.visible, "has_body": obj.has_body, "asset": obj.asset_state.name.lower(),
            "transform": {"position": _vector(transform.position), "scale": _vector(transform.scale),
                          "rotation": {"pitch": rotation.pitch, "yaw": rotation.yaw, "roll": rotation.roll}}}


def _material(value):
    result = {}
    for key in type(value).__annotations__:
        field = getattr(value, key)
        if field is None:
            continue
        if key == "base_color":
            field = [field.r, field.g, field.b, field.a]
        elif key in ("emissive", "specular_color"):
            field = _vector(field)
        result[key] = field
    return result


def _camera_row(obj):
    pose, view, projection = obj.pose, obj.view, obj.projection
    return {"pose": {"position": _vector(pose.position), "forward": _vector(pose.forward),
                     "world_up": _vector(pose.world_up), "fov": pose.fov},
            "view": {"open": view.open, "width": view.width, "height": view.height},
            "projection": {"near_plane": projection.near_plane, "far_plane": projection.far_plane,
                           "mirrored": projection.mirrored}}


def _patch(value, fields, allowed):
    """Apply only supplied fields to a detached SDK value before writing it back."""
    for name in allowed:
        item = fields.get(name)
        if item is None:
            continue
        if name in ("position", "forward", "world_up", "scale"):
            if not isinstance(item, list) or len(item) != 3:
                raise ValueError(f"{name} must be a three-element array")
            item = native.require().vec3(*item)
        elif name == "rotation":
            item = _patch(value.rotation, item, ("pitch", "yaw", "roll"))
        setattr(value, name, item)
    return value


_TRANSFORM = ("position", "rotation", "scale")
_CAMERA_FIELDS = {
    "pose": ("position", "forward", "world_up", "fov"),
    "view": ("open", "width", "height"),
    "projection": ("near_plane", "far_plane", "mirrored"),
}


@_tool
def engine_info() -> dict:
    """Return the engine version, whether it is initialized, and whether exit was requested."""
    state = native.require().engine.state()
    return {"version": state.version, "initialized": state.initialized, "should_exit": state.should_exit}


@_tool
def scene_list() -> dict:
    """List the live scenes as ``{"scenes": [...]}`` with id, name, enabled and simulation."""
    return {"scenes": [_scene_row(world) for world in native.require().engine.scenes()]}


@_tool
def scene_create(name: str = "") -> int:
    """Create a scene and return its id. `name` is free-form and may be empty."""
    return native.require().engine.create_scene(name).id


@_tool
def scene_info(scene: int) -> dict:
    """Return one scene: name, flags, asset counts, bounds, actor/camera counts, active camera."""
    world = _scene(scene)
    assets, active = world.assets, world.active_camera
    return {**_scene_row(world), "actors": world.actor_count, "cameras": world.camera_count,
            "active_camera": active.id if active is not None else None,
            "bounds": _bounds(world.bounds),
            "assets": {"ready": assets.ready, "loading": assets.loading, "failed": assets.failed}}


@_tool
def scene_destroy(scene: int) -> None:
    """Destroy a scene and every actor, camera and model reference it owns."""
    _scene(scene).destroy()


@_tool
def actor_list(scene: int) -> dict:
    """List the actors of a scene as ``{"actors": [...]}`` (id, guid, name, visible, asset)."""
    return {"actors": [_actor_row(obj) for obj in _scene(scene).actors]}


@_tool
def actor_create(scene: int, name: str = "", guid: str = "", transform: dict | None = None,
                 model: str | None = None, visible: bool = True) -> int:
    """Create an actor in a scene and return its id.

    `transform` is the usual ``{"position": [x, y, z], "rotation": {...}, "scale": [...]}``
    object; omitted fields keep their defaults. `model` is a model path to import and attach;
    leave it None for an empty actor.
    """
    sdk = native.require()
    desc = sdk.actor_desc()
    desc.name, desc.guid, desc.visible = name, guid, visible
    if transform is not None:
        desc.transform = _patch(desc.transform, transform, _TRANSFORM)
    if model is not None:
        geometry = sdk.geometry_desc()
        geometry.model = model
        desc.geometry = geometry
    return _scene(scene).create_actor(desc=desc).id


@_tool
def actor_info(scene: int, actor: int) -> dict:
    """Return one actor: name, guid, visibility, asset state, transform, bounds, materials."""
    obj = _actor(scene, actor)
    return {**_actor_row(obj), "bounds": _bounds(obj.bounds),
            "materials": [_material(item) for item in obj.materials]}


@_tool
def actor_set_transform(scene: int, actor: int, position: list[float] | None = None,
                        rotation: dict | None = None,
                        scale: list[float] | None = None) -> None:
    """Move an actor. Only the given fields are sent; the rest keep their current value."""
    obj = _actor(scene, actor)
    obj.transform = _patch(obj.transform, {"position": position, "rotation": rotation, "scale": scale},
                           _TRANSFORM)


@_tool
def actor_set_visible(scene: int, actor: int, visible: bool) -> None:
    """Show or hide an actor without destroying it."""
    _actor(scene, actor).visible = visible


@_tool
def actor_destroy(scene: int, actor: int) -> None:
    """Destroy one actor and drop its bridge id."""
    _actor(scene, actor).destroy()


@_tool
def camera_list(scene: int) -> dict:
    """List the cameras of a scene as ``{"cameras": [...]}`` with pose, view and projection."""
    return {"cameras": [dict(_camera_row(obj), id=obj.id, active=obj.active)
                        for obj in _scene(scene).cameras]}


@_tool
def camera_create(scene: int, desc: dict | None = None) -> int:
    """Create a camera and return its id. `desc` may carry pose, view and projection objects."""
    value = native.require().camera_desc()
    for name, allowed in _CAMERA_FIELDS.items():
        if desc is not None and desc.get(name) is not None:
            setattr(value, name, _patch(getattr(value, name), desc[name], allowed))
    return _scene(scene).create_camera(value).id


@_tool
def camera_info(scene: int, camera: int) -> dict:
    """Return one camera's pose, view and projection."""
    return _camera_row(_camera(scene, camera))


@_tool
def camera_set_pose(scene: int, camera: int, position: list[float] | None = None,
                    forward: list[float] | None = None,
                    world_up: list[float] | None = None,
                    fov: float | None = None) -> None:
    """Place/aim a camera. Only the given fields are sent; the rest keep their current value."""
    obj = _camera(scene, camera)
    fields = {"position": position, "forward": forward, "world_up": world_up, "fov": fov}
    obj.pose = _patch(obj.pose, fields, _CAMERA_FIELDS["pose"])


@_tool
def camera_set_view(scene: int, camera: int, open: bool | None = None,
                    width: int | None = None, height: int | None = None) -> None:
    """Show/hide the camera view or change its resolution."""
    obj = _camera(scene, camera)
    fields = {"open": open, "width": width, "height": height}
    obj.view = _patch(obj.view, fields, _CAMERA_FIELDS["view"])


@_tool
def camera_set_projection(scene: int, camera: int, near_plane: float | None = None,
                          far_plane: float | None = None,
                          mirrored: bool | None = None) -> None:
    """Change the projection planes or mirroring."""
    obj = _camera(scene, camera)
    fields = {"near_plane": near_plane, "far_plane": far_plane, "mirrored": mirrored}
    obj.projection = _patch(obj.projection, fields, _CAMERA_FIELDS["projection"])


@_tool
def camera_set_active(scene: int, camera: int) -> None:
    """Make this camera the scene's active camera (the one the renderer uses)."""
    _camera(scene, camera).activate()


@_tool
def camera_destroy(scene: int, camera: int) -> None:
    """Destroy one camera."""
    _camera(scene, camera).destroy()


@_tool
def model_import(scene: int, path: str, desc: dict | None = None) -> int:
    """Import a model file for a scene and return the model id usable in `actor_create`.

    `desc` may carry ``import_flags`` and ``scale``. A nonzero ``model_id`` reuses a model
    in the same scene without importing the path again.
    """
    world = _scene(scene)
    options = desc or {}
    if options.get("model_id"):
        model = world.model(options["model_id"])
        if model is None:
            raise BridgeError("SERVICE_FAILED", "unknown model in this scene")
        return model.id
    return world.import_model(path, scale=options.get("scale", 1.0),
                              import_flags=options.get("import_flags", 0)).id


TOOLS = (
    engine_info,
    scene_list,
    scene_create,
    scene_info,
    scene_destroy,
    actor_list,
    actor_create,
    actor_info,
    actor_set_transform,
    actor_set_visible,
    actor_destroy,
    camera_list,
    camera_create,
    camera_info,
    camera_set_pose,
    camera_set_view,
    camera_set_projection,
    camera_set_active,
    camera_destroy,
    model_import,
)
