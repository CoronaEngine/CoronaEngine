"""Scene tools exposed over MCP.

Each function is a thin, typed wrapper over the dynamic registry: argument shaping for a model,
nothing else. It reaches the registry through ``bridge.call``, so errors stay ``BridgeError`` and
a client sees the same code the editor would.

Editor scripts do not need this layer: they call the namespaces the native module generates
(``CoronaEngine.scene.create(...)``). Tool names are the function names (``scene_create``,
``actor_set_transform``, ...) and their docstrings are served to MCP clients as descriptions.
"""

from bridge import call


def engine_info() -> dict:
    """Return the engine version, whether it is initialized, and whether exit was requested."""
    return call("engine.info")


def scene_list() -> dict:
    """List the live scenes as ``{"scenes": [...]}`` with id, name, enabled and simulation."""
    return {"scenes": call("scene.list")}


def scene_create(name: str = "") -> int:
    """Create a scene and return its id. `name` is free-form and may be empty."""
    return call("scene.create", name)


def scene_info(scene: int) -> dict:
    """Return one scene: name, flags, asset counts, bounds, actor/camera counts, active camera."""
    return call("scene.info", scene)


def scene_destroy(scene: int) -> None:
    """Destroy a scene and every actor, camera and model reference it owns."""
    call("scene.destroy", scene)


def actor_list(scene: int) -> dict:
    """List the actors of a scene as ``{"actors": [...]}`` (id, guid, name, visible, asset)."""
    return {"actors": call("actor.list", scene)}


def actor_create(scene: int, name: str = "", guid: str = "", transform: dict | None = None,
                 model: str | None = None, visible: bool = True) -> int:
    """Create an actor in a scene and return its id.

    `transform` is the usual ``{"position": [x, y, z], "rotation": {...}, "scale": [...]}``
    object; omitted fields keep their defaults. `model` is a model path to import and attach;
    leave it None for an empty actor.
    """
    desc: dict = {"visible": visible}
    if name:
        desc["name"] = name
    if guid:
        desc["guid"] = guid
    if transform is not None:
        desc["transform"] = transform
    if model is not None:
        desc["geometry"] = {"model": model}
    return call("actor.create", scene, desc)


def actor_info(scene: int, actor: int) -> dict:
    """Return one actor: name, guid, visibility, asset state, transform, bounds, materials."""
    return call("actor.info", scene, actor)


def actor_set_transform(scene: int, actor: int, position: list[float] | None = None,
                        rotation: dict | None = None,
                        scale: list[float] | None = None) -> None:
    """Move an actor. Only the given fields are sent; the rest keep their current value."""
    transform: dict = {}
    if position is not None:
        transform["position"] = position
    if rotation is not None:
        transform["rotation"] = rotation
    if scale is not None:
        transform["scale"] = scale
    call("actor.set_transform", scene, actor, transform)


def actor_set_visible(scene: int, actor: int, visible: bool) -> None:
    """Show or hide an actor without destroying it."""
    call("actor.set_visible", scene, actor, visible)


def actor_destroy(scene: int, actor: int) -> None:
    """Destroy one actor and drop its bridge id."""
    call("actor.destroy", scene, actor)


def camera_list(scene: int) -> dict:
    """List the cameras of a scene as ``{"cameras": [...]}`` with pose, view and projection."""
    return {"cameras": call("camera.list", scene)}


def camera_create(scene: int, desc: dict | None = None) -> int:
    """Create a camera and return its id. `desc` may carry pose, view and projection objects."""
    return call("camera.create", scene, desc or {})


def camera_info(scene: int, camera: int) -> dict:
    """Return one camera's pose, view and projection."""
    return call("camera.info", scene, camera)


def camera_set_pose(scene: int, camera: int, position: list[float] | None = None,
                    forward: list[float] | None = None,
                    world_up: list[float] | None = None,
                    fov: float | None = None) -> None:
    """Place/aim a camera. Only the given fields are sent; the rest keep their current value."""
    pose: dict = {}
    if position is not None:
        pose["position"] = position
    if forward is not None:
        pose["forward"] = forward
    if world_up is not None:
        pose["world_up"] = world_up
    if fov is not None:
        pose["fov"] = fov
    call("camera.set_pose", scene, camera, pose)


def camera_set_view(scene: int, camera: int, open: bool | None = None,
                    width: int | None = None, height: int | None = None) -> None:
    """Show/hide the camera view or change its resolution."""
    view: dict = {}
    if open is not None:
        view["open"] = open
    if width is not None:
        view["width"] = width
    if height is not None:
        view["height"] = height
    call("camera.set_view", scene, camera, view)


def camera_set_projection(scene: int, camera: int, near_plane: float | None = None,
                          far_plane: float | None = None,
                          mirrored: bool | None = None) -> None:
    """Change the projection planes or mirroring."""
    projection: dict = {}
    if near_plane is not None:
        projection["near_plane"] = near_plane
    if far_plane is not None:
        projection["far_plane"] = far_plane
    if mirrored is not None:
        projection["mirrored"] = mirrored
    call("camera.set_projection", scene, camera, projection)


def camera_set_active(scene: int, camera: int) -> None:
    """Make this camera the scene's active camera (the one the renderer uses)."""
    call("camera.set_active", scene, camera)


def camera_destroy(scene: int, camera: int) -> None:
    """Destroy one camera."""
    call("camera.destroy", scene, camera)


def model_import(scene: int, path: str, desc: dict | None = None) -> int:
    """Import a model file for a scene and return the model id usable in `actor_create`.

    `desc` may carry ``import_flags``, ``scale`` or an existing ``model_id`` to reuse.
    """
    return call("model.import", scene, path, desc or {})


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
