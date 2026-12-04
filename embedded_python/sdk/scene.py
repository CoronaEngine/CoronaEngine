"""Scene-level functions (``scene.*``).

A scene id is an integer minted by the bridge. Writes land on the engine's next tick, so a
value read right after a write is still the previously committed one.
"""

from .calls import call


def create(name=""):
    """Create a scene and return its id."""
    return call("scene.create", name)


def destroy(scene):
    call("scene.destroy", scene)


def info(scene):
    return call("scene.info", scene)


def set_name(scene, name):
    call("scene.set_name", scene, name)


def assets(scene):
    """Ready/loading/failed counts for every actor in the scene."""
    return call("scene.assets", scene)


def environment(scene):
    return call("scene.environment", scene)


def set_environment(scene, environment):
    call("scene.set_environment", scene, environment)


def set_enabled(scene, enabled):
    call("scene.set_enabled", scene, enabled)


def set_simulation_enabled(scene, enabled):
    call("scene.set_simulation_enabled", scene, enabled)
