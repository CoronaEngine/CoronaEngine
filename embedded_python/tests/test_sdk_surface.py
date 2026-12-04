"""Every wrapper is a name, an argument order and a default; this table pins the names."""

import inspect

import pytest

from host import native
from sdk import actor, camera, model, scene


EXPECTED = {
    scene: {
        "create": "scene.create",
        "destroy": "scene.destroy",
        "info": "scene.info",
        "set_name": "scene.set_name",
        "assets": "scene.assets",
        "environment": "scene.environment",
        "set_environment": "scene.set_environment",
        "set_enabled": "scene.set_enabled",
        "set_simulation_enabled": "scene.set_simulation_enabled",
    },
    actor: {
        "list": "actor.list",
        "create": "actor.create",
        "destroy": "actor.destroy",
        "info": "actor.info",
        "transform": "actor.transform",
        "set_transform": "actor.set_transform",
        "set_visible": "actor.set_visible",
        "set_name": "actor.set_name",
        "set_materials": "actor.set_materials",
        "bounds": "actor.bounds",
        "asset_state": "actor.asset_state",
    },
    camera: {
        "list": "camera.list",
        "create": "camera.create",
        "destroy": "camera.destroy",
        "info": "camera.info",
        "set_pose": "camera.set_pose",
        "set_view": "camera.set_view",
        "set_projection": "camera.set_projection",
        "set_active": "camera.set_active",
    },
    model: {
        "import_model": "model.import",
        "state": "model.state",
        "release": "model.release",
    },
}


class Recorder:
    def __init__(self):
        self.calls = []

    def dynamic_call(self, name, *args):
        self.calls.append((name, args))

    def dynamic_functions(self):
        return []


@pytest.fixture
def recorder():
    recorded = Recorder()
    native.reset()
    native.install(recorded)
    yield recorded.calls
    native.reset()


def _required_positional(function):
    return [parameter for parameter in inspect.signature(function).parameters.values()
            if parameter.default is parameter.empty
            and parameter.kind is parameter.POSITIONAL_OR_KEYWORD]


def test_every_wrapper_calls_its_own_dynamic_name(recorder):
    for module, functions in EXPECTED.items():
        for name, dynamic_name in functions.items():
            function = getattr(module, name)
            function(*[None] * len(_required_positional(function)))
            assert recorder[-1][0] == dynamic_name
    assert len(recorder) == 31


def test_no_public_wrapper_is_unpinned():
    for module, functions in EXPECTED.items():
        public = {
            name for name, value in vars(module).items()
            if callable(value) and not name.startswith("_")
            and getattr(value, "__module__", None) == module.__name__
        }
        assert public == set(functions), f"{module.__name__} has an unpinned public function"
