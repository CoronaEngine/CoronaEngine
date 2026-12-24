"""MCP keeps public IDs and JSON records at the reflected-object boundary."""
import json
from types import SimpleNamespace as NS

import pytest

from errors import BridgeError
from host import native
from mcp_server import tools


def vector(x=0, y=0, z=0):
    return NS(x=x, y=y, z=z)


def transform():
    return NS(position=vector(), rotation=NS(pitch=0, yaw=0, roll=0), scale=vector(1, 1, 1))


@pytest.fixture
def world():
    actor = NS(id=2, name="Box", guid="box", visible=True, model_path="box.obj",
               transform=transform(), has_body=False, asset_state=NS(name="Ready"),
               materials=[], bounds=NS(min=vector(), max=vector(1, 2, 3)))
    camera = NS(id=4, active=True, pose=NS(position=vector(1, 2, 3), forward=vector(0, 0, 1),
                world_up=vector(0, 1, 0), fov=50), view=NS(open=True, width=800, height=600),
                projection=NS(near_plane=0.1, far_plane=500, mirrored=True))
    scene = NS(id=1, name="main", enabled=True, simulation_enabled=False, actors=[actor],
               cameras=[camera], active_camera=camera, actor_count=1, camera_count=1,
               assets=NS(ready=1, loading=0, failed=0), bounds=actor.bounds)
    scene.actor_by_id = lambda key: next((item for item in scene.actors if item.id == key), None)

    def get(key):
        if key != 1:
            raise ValueError("unknown scene")
        return scene

    engine = NS(scenes=lambda: [scene], create_scene=lambda name: NS(id=7, name=name),
                state=lambda: NS(version="0.5.0", initialized=True, should_exit=False))
    # No flat registry or legacy functions are installed.
    sdk = NS(scene=NS(get=get), engine=engine, vec3=vector, geometry_desc=NS,
             actor_desc=lambda: NS(transform=transform(), geometry=None),
             camera_desc=lambda: NS(pose=camera.pose, view=camera.view, projection=camera.projection))
    native.install(sdk)
    yield scene
    native.reset()


def test_engine_and_scene_records(world):
    assert tools.engine_info() == {"version": "0.5.0", "initialized": True, "should_exit": False}
    assert tools.scene_create("main") == 7
    summary = {"id": 1, "name": "main", "enabled": True, "simulation": False}
    assert tools.scene_list() == {"scenes": [summary]}
    assert tools.scene_info(1) == dict(summary, actors=1, cameras=1, active_camera=4,
        assets={"ready": 1, "loading": 0, "failed": 0}, bounds={"min": [0, 0, 0], "max": [1, 2, 3]})
    world.active_camera = None
    assert tools.scene_info(1)["active_camera"] is None


def test_actor_creation_uses_native_values_and_defaults(world):
    created = []
    def create(desc):
        created.append(desc)
        return NS(id=3)
    world.create_actor = create
    assert tools.actor_create(1, "wolf", "wolf-guid", {"position": [4, 5, 6]}, "wolf.fbx", False) == 3
    wolf = created[0]
    assert (wolf.name, wolf.guid, wolf.visible) == ("wolf", "wolf-guid", False)
    assert wolf.transform.position == vector(4, 5, 6) and wolf.geometry.model == "wolf.fbx"
    tools.actor_create(1)
    assert created[1].geometry is None and created[1].visible


def test_transform_updates_preserve_other_components(world):
    tools.actor_set_transform(1, 2, rotation={"yaw": 0.5}, scale=[2, 3, 4])
    tools.actor_set_transform(1, 2, position=[4, 5, 6], rotation={"pitch": 0.25})
    tools.actor_set_visible(1, 2, False)
    actor = tools.actor_info(1, 2)
    assert actor["transform"] == {"position": [4, 5, 6], "scale": [2, 3, 4],
                                  "rotation": {"pitch": 0.25, "yaw": 0.5, "roll": 0}}
    assert actor["route"] == "box.obj" and actor["asset"] == "ready" and not actor["visible"]
    assert actor.pop("materials") == []
    actor.pop("bounds")
    assert tools.actor_list(1) == {"actors": [actor]}
    json.dumps(actor)


def test_camera_records_and_partial_updates(world):
    tools.camera_set_pose(1, 4, fov=65)
    tools.camera_set_view(1, 4, open=False)
    tools.camera_set_projection(1, 4, mirrored=False)
    info = tools.camera_info(1, 4)
    assert info["pose"]["position"] == [1, 2, 3] and info["pose"]["fov"] == 65
    assert info["view"] == {"open": False, "width": 800, "height": 600}
    assert info["projection"] == {"near_plane": 0.1, "far_plane": 500, "mirrored": False}
    assert tools.camera_list(1) == {"cameras": [dict(info, id=4, active=True)]}
    json.dumps(info)


def test_model_import_returns_id(world):
    calls = []
    def create(path, scale, import_flags):
        calls.append((path, scale, import_flags))
        return NS(id=9)
    world.import_model = create
    assert tools.model_import(1, "wolf.fbx", {"scale": 2, "import_flags": 3}) == 9
    assert calls == [("wolf.fbx", 2, 3)]


def test_reuse_checks_model_in_requested_scene(world):
    world.model = lambda key: NS(id=9) if key == 9 else None
    assert tools.model_import(1, "wolf.fbx", {"model_id": 9}) == 9
    with pytest.raises(BridgeError, match="unknown model"):
        tools.model_import(1, "wolf.fbx", {"model_id": 10})


def test_native_errors_keep_their_codes(world):
    error = BridgeError("INVALID_ARGUMENT", "bad camera")
    def fail():
        raise error
    world.cameras[0].activate = fail
    with pytest.raises(BridgeError) as raised:
        tools.camera_set_active(1, 4)
    assert raised.value is error


def test_stale_ids_are_not_cached(world):
    tools.actor_info(1, 2)
    world.actors.clear()
    with pytest.raises(BridgeError) as error:
        tools.actor_set_visible(1, 2, True)
    assert error.value.code == "SERVICE_FAILED"


@pytest.mark.parametrize("fn,args", [(tools.scene_info, (10,)), (tools.actor_info, (1, 4)),
                                     (tools.camera_info, (1, 2)), (tools.camera_set_pose, (1, 4, [1]))])
def test_bad_requests_have_coded_errors(world, fn, args):
    with pytest.raises(BridgeError) as error:
        fn(*args)
    assert error.value.code == "SERVICE_FAILED"


def test_tool_names_are_unique():
    assert len({tool.__name__ for tool in tools.TOOLS}) == len(tools.TOOLS) == 20
