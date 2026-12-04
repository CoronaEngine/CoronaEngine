"""Actor functions (``actor.*``).

``desc``, ``transform`` and ``materials`` are passed through as plain Python objects; the
bridge parses them with the same rules the Web frontend uses.
"""

from .calls import call


def list(scene):
    return call("actor.list", scene)


def create(scene, desc):
    """Create an actor from a description dict and return its bridge id."""
    return call("actor.create", scene, desc)


def destroy(scene, actor):
    call("actor.destroy", scene, actor)


def info(scene, actor):
    return call("actor.info", scene, actor)


def transform(scene, actor):
    return call("actor.transform", scene, actor)


def set_transform(scene, actor, transform):
    call("actor.set_transform", scene, actor, transform)


def set_visible(scene, actor, visible):
    call("actor.set_visible", scene, actor, visible)


def set_name(scene, actor, name):
    call("actor.set_name", scene, actor, name)


def set_materials(scene, actor, materials):
    call("actor.set_materials", scene, actor, materials)


def bounds(scene, actor):
    return call("actor.bounds", scene, actor)


def asset_state(scene, actor):
    """queued / loading / ready / failed."""
    return call("actor.asset_state", scene, actor)
