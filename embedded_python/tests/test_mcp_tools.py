"""The MCP tools are thin wrappers over the scene SDK."""

import pytest

from host import native
from mcp_server import tools


class FakeModule:
    def __init__(self, results=None, error=None):
        self.results = dict(results or {})
        self.calls = []
        self.error = error

    def dynamic_call(self, name, *args):
        self.calls.append((name, args))
        if self.error is not None:
            raise self.error
        return self.results.get(name)

    def dynamic_functions(self):
        return list(self.results)

    def should_stop(self):
        return False


@pytest.fixture(autouse=True)
def clean_native():
    native.reset()
    yield
    native.reset()


@pytest.fixture()
def module():
    module = FakeModule(results={
        "engine.info": {"version": "0.5.0", "initialized": True, "should_exit": False},
        "scene.list": [{"id": 1, "name": "main"}],
        "scene.create": 7,
        "actor.create": 3,
        "model.import": 9,
    })
    native.install(module)
    return module


def test_engine_info_forwards_the_dynamic_call(module):
    assert tools.engine_info() == {
        "version": "0.5.0", "initialized": True, "should_exit": False}
    assert module.calls == [("engine.info", ())]


def test_scene_calls_forward_ids_and_names(module):
    module.results["scene.destroy"] = None

    assert tools.scene_create("main") == 7
    tools.scene_destroy(1)

    assert module.calls == [
        ("scene.create", ("main",)),
        ("scene.destroy", (1,)),
    ]


def test_actor_create_builds_a_compact_description(module):
    assert tools.actor_create(1, name="box", guid="box-1",
                              transform={"position": [1, 2, 3]},
                              model="wolf.fbx") == 3

    name, args = module.calls[0]
    assert name == "actor.create"
    assert args == (1, {
        "visible": True,
        "name": "box",
        "guid": "box-1",
        "transform": {"position": [1, 2, 3]},
        "geometry": {"model": "wolf.fbx"},
    })


def test_actor_create_omits_empty_optionals(module):
    tools.actor_create(1)

    name, args = module.calls[0]
    assert name == "actor.create"
    assert args == (1, {"visible": True})


def test_actor_set_transform_only_sends_the_given_fields(module):
    tools.actor_set_transform(1, 2, position=[4, 5, 6])

    assert module.calls == [
        ("actor.set_transform", (1, 2, {"position": [4, 5, 6]})),
    ]


def test_actor_destroy_and_camera_helpers_forward_their_ids(module):
    module.results.update({"actor.destroy": None, "camera.list": []})

    tools.actor_destroy(1, 2)
    tools.camera_list(1)

    assert module.calls == [
        ("actor.destroy", (1, 2)),
        ("camera.list", (1,)),
    ]


def test_model_import_forwards_the_description(module):
    assert tools.model_import(1, "wolf.fbx", {"scale": 2.0}) == 9

    assert module.calls == [
        ("model.import", (1, "wolf.fbx", {"scale": 2.0})),
    ]


def test_a_bridge_error_reaches_the_caller_unchanged():
    native.install(FakeModule(error=ValueError("unknown scene 1")))

    from errors import BridgeError

    with pytest.raises(BridgeError) as error:
        tools.scene_info(1)
    assert error.value.code == "SERVICE_FAILED"


def test_scene_list_wraps_the_dynamic_result(module):
    assert tools.scene_list() == {"scenes": [{"id": 1, "name": "main"}]}


def test_actor_and_camera_lists_are_wrapped(module):
    module.results.update({"actor.list": [], "camera.list": []})

    assert tools.actor_list(1) == {"actors": []}
    assert tools.camera_list(1) == {"cameras": []}


def test_camera_pose_only_sends_the_given_fields(module):
    module.results["camera.set_pose"] = None

    tools.camera_set_pose(1, 4, position=[0, 1, -5], fov=55.0)

    assert module.calls == [
        ("camera.set_pose", (1, 4, {"position": [0, 1, -5], "fov": 55.0})),
    ]


def test_camera_set_active_forwards_ids(module):
    module.results["camera.set_active"] = None

    tools.camera_set_active(1, 4)

    assert module.calls == [("camera.set_active", (1, 4))]


def test_every_tool_is_documented_and_unique():
    names = [tool.__name__ for tool in tools.TOOLS]
    assert len(names) == len(set(names))
    for tool in tools.TOOLS:
        assert tool.__doc__ and tool.__doc__.strip(), f"{tool.__name__} has no docstring"
