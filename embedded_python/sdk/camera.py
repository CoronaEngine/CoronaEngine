"""Camera functions (``camera.*``)."""

from .calls import call


def list(scene):
    """Cameras the bridge created in this scene, with the active one flagged."""
    return call("camera.list", scene)


def create(scene, desc=None):
    return call("camera.create", scene, {} if desc is None else desc)


def destroy(scene, camera):
    call("camera.destroy", scene, camera)


def info(scene, camera):
    return call("camera.info", scene, camera)


def set_pose(scene, camera, pose):
    call("camera.set_pose", scene, camera, pose)


def set_view(scene, camera, view):
    call("camera.set_view", scene, camera, view)


def set_projection(scene, camera, projection):
    call("camera.set_projection", scene, camera, projection)


def set_active(scene, camera):
    call("camera.set_active", scene, camera)
