"""MCP keeps public IDs and JSON records at the reflected-object boundary."""
import json
from types import SimpleNamespace as NS

import pytest

from shared.errors import BridgeError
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
    names = [tool.__name__ for tool in tools.registered_tools()]
    assert len(set(names)) == len(names)
    assert {"blueprint_catalog", "actor_set_visible", "edit_begin"} <= set(names)


def test_actor_history_is_owned_and_preserves_unrelated_changes(world, tmp_path, monkeypatch):
    from shared import project_service
    from shared import signals
    monkeypatch.setattr(project_service, "_project", {"root": tmp_path, "scene": 1})
    actor = world.actors[0]
    alice = signals.OperationOrigin("mcp-a", user_id="alice", agent_id="agent-a")
    bob = signals.OperationOrigin("mcp-b", user_id="bob", agent_id="agent-b")
    with signals.operation_scope(alice):
        tools.actor_set_transform(1, 2, rotation={"yaw": 0.75})
    with signals.operation_scope(bob):
        with pytest.raises(BridgeError, match="No matching"):
            tools.actor_undo(1)
        tools.actor_set_transform(1, 2, position=[3, 4, 5])
    with signals.operation_scope(alice):
        tools.actor_undo(1)
        assert actor.transform.rotation.yaw == 0
        assert actor.transform.position == vector(3, 4, 5)
        tools.actor_undo(1, redo=True)
        assert actor.transform.rotation.yaw == 0.75
        actor.transform.rotation.yaw = 1
        with pytest.raises(BridgeError) as error:
            tools.actor_undo(1)
        assert error.value.code == "CONFLICT"
        assert actor.transform.rotation.yaw == 1
        tools.actor_set_visible(1, 2, False)
        tools.actor_undo(1)
        assert actor.visible


def test_direct_stateless_undo_requires_private_key_and_recovers_after_torn_log(world, tmp_path, monkeypatch):
    import json
    from shared import project_service
    from shared import signals
    monkeypatch.setattr(project_service, "_project", {"root": tmp_path, "scene": 1})
    log = tmp_path / "logs/operations.jsonl"
    log.parent.mkdir()
    log.write_bytes(b'{"truncated":')
    with signals.operation_scope(signals.OperationOrigin("a", stateless=True)):
        result = tools.actor_set_visible(1, 2, False)
        with pytest.raises(BridgeError):
            tools.actor_undo(1)
    with signals.operation_scope(signals.OperationOrigin("b", stateless=True)):
        key = result["historyKey"]
        with pytest.raises(BridgeError):
            tools.actor_undo(1, history_key="wrong")
        tools.actor_undo(1, history_key=key)
        assert world.actors[0].visible
        tools.actor_undo(1, redo=True, history_key=key)
        assert not world.actors[0].visible
    raw = log.read_text("utf8")
    token = project_service.operation_session().token
    assert key not in raw and token not in raw
    rows = [json.loads(line) for line in raw.splitlines()[1:]]
    assert rows[0]["action"] == "edit.begin" and len({r["sessionId"] for r in rows}) == 1
    project_service._project["operation_session"] = "reopened"
    with signals.operation_scope(signals.OperationOrigin("b", stateless=True)):
        with pytest.raises(BridgeError):
            tools.actor_undo(1, history_key=key)
        assert tools.edit_status(1)["recent"][0]["id"] == rows[0]["id"]


def test_edit_lease_transactions_and_expiry(world, tmp_path, monkeypatch):
    from editor import leases as editor_leases
    from shared import project_service
    from shared import signals
    monkeypatch.setattr(project_service, "_project", {"root": tmp_path, "scene": 1})
    now = [1.]
    monkeypatch.setattr(editor_leases, "monotonic", lambda: now[0])
    alice = signals.OperationOrigin("shared", agent_id="a")
    bob = signals.OperationOrigin("shared", agent_id="b")
    target = {"documentId": 1, "objectId": 2, "property": "transform.position.0"}
    with signals.operation_scope(alice):
        session = tools.edit_status(1)["session"]
        lease = tools.edit_begin(session, "scene", target)
        key = lease["leaseId"]
        tools.actor_set_transform(1, 2, position=[1, 2, 3], lease_id=key)
        now[0] = 21
        tools.edit_renew(session, key)
    now[0] = 34
    with signals.operation_scope(bob):
        state = tools.edit_status(1)
        assert key not in json.dumps(state) and state["active"][0]["agentId"] == "a"
        for op in [lambda: tools.actor_set_transform(1, 2, rotation={"yaw": 1}),
                   lambda: tools.actor_destroy(1, 2), lambda: tools.edit_finish(session, key),
                   lambda: tools.edit_renew(session, key),
                   lambda: tools.actor_set_transform(1, 2, position=[0]*3, lease_id=key)]:
            with pytest.raises(BridgeError) as error:
                op()
            assert error.value.code == "CONFLICT"
        tools.actor_set_visible(1, 2, False)
        assert not world.actors[0].visible
    with signals.operation_scope(alice):
        with pytest.raises(BridgeError):
            tools.actor_set_visible(1, 2, True, lease_id=key)
        now[0] = 52
        with pytest.raises(BridgeError):
            tools.actor_set_transform(1, 2, position=[0]*3, lease_id=key)
        assert world.actors[0].transform.position == vector(1, 2, 3)
        assert not tools.edit_status(1)["active"]
    data = (tmp_path / "logs/operations.jsonl").read_text(encoding="utf8")
    assert key not in data
    rows = [json.loads(line) for line in data.splitlines()]
    assert [r["action"] for r in rows if r.get("editId") == lease["editId"]] == [
        "edit.begin", "actor_set_transform", "edit.expired"]


def test_simultaneous_claims_have_one_winner_and_disconnect_releases(world, tmp_path, monkeypatch):
    from concurrent.futures import ThreadPoolExecutor
    from threading import Barrier
    from editor import leases as editor_leases
    from shared import project_service
    from shared import signals
    monkeypatch.setattr(project_service, "_project", {"root": tmp_path, "scene": 1})
    session = tools.edit_status(1)["session"]
    barrier = Barrier(2)

    def claim(client):
        with signals.operation_scope(signals.OperationOrigin(client)):
            barrier.wait(timeout=5)
            try:
                return signals.dispatch("editor.lease", {"session": session, "action": "begin",
                    "domain": "scene", "target": {"documentId": 1, "objectId": 2}})
            except BridgeError as error:
                assert error.code == "CONFLICT"
    with ThreadPoolExecutor(max_workers=2) as pool:
        results = list(pool.map(claim, ["left", "right"]))
    assert sum(bool(result) for result in results) == 1
    active, = tools.edit_status(1)["active"]
    with signals.operation_scope(signals.OperationOrigin("other")):
        with pytest.raises(BridgeError):
            tools.actor_set_visible(1, 2, False)
    editor_leases.cleanup(active["clientId"])
    assert tools.edit_status(1)["active"] == []
    assert tools.edit_status(1)["recent"][-1]["action"] == "edit.cancel"


def test_camera_leases_are_distinct_and_structural_writes_exclude_all_cameras(world, tmp_path, monkeypatch):
    from shared import project_service
    from shared import signals
    monkeypatch.setattr(project_service, "_project", {"root": tmp_path, "scene": 1})
    owner = signals.OperationOrigin("camera-editor")
    other = signals.OperationOrigin("camera-agent")
    session = tools.edit_status(1)["session"]
    target = {"documentId": 1, "kind": "camera", "objectId": 4}
    with signals.operation_scope(owner):
        lease = tools.edit_begin(session, "scene", target)
        key = lease["leaseId"]
        tools.camera_set_pose(1, 4, fov=49, lease_id=key)
        with pytest.raises(BridgeError):
            tools.camera_set_active(1, 4, lease_id=key)
    with signals.operation_scope(other):
        for op in [lambda: tools.camera_set_pose(1, 4, fov=18),
                   lambda: tools.camera_set_view(1, 4, width=256),
                   lambda: tools.camera_set_projection(1, 4, near_plane=10),
                   lambda: tools.camera_destroy(1, 4), lambda: tools.camera_create(1),
                   lambda: tools.camera_set_active(1, 4), lambda: tools.scene_destroy(1)]:
            with pytest.raises(BridgeError) as error:
                op()
            assert error.value.code == "CONFLICT"
        for scope in [{"documentId": 1, "objectId": 4}, {**target, "objectId": 9},
                      {"documentId": 1, "kind": "environment"}]:
            other_key = tools.edit_begin(session, "scene", scope)["leaseId"]
            tools.edit_finish(session, other_key)
    assert world.cameras[0].pose.fov == 49
    with signals.operation_scope(owner):
        tools.edit_finish(session, key)
        with pytest.raises(BridgeError):
            tools.camera_set_pose(1, 4, fov=18, lease_id=key)
    with signals.operation_scope(other):
        tools.camera_set_pose(1, 4, fov=60)
    assert world.cameras[0].pose.fov == 60
    data = (tmp_path / "logs/operations.jsonl").read_text(encoding="utf8")
    assert key not in data
    assert [r["action"] for r in map(json.loads, data.splitlines())
            if r.get("editId") == lease["editId"]] == ["edit.begin", "camera_set_pose", "edit.end"]


def test_collection_leases_protect_import_creation_and_scene_lifetime(world, tmp_path, monkeypatch):
    from shared import project_service
    from shared import signals
    monkeypatch.setattr(project_service, "_project", {"root": tmp_path, "scene": 1})
    session = tools.edit_status(1)["session"]
    for kind, calls in [
        ("assets", [lambda: tools.model_import(1, "asset.obj"), lambda: tools.actor_create(1)]),
        ("scenes", [lambda: tools.scene_create("other")]),
        ("scene", [lambda: tools.actor_set_visible(1, 2, False), lambda: tools.camera_destroy(1, 4),
                   lambda: tools.model_import(1, "asset.obj")]),
    ]:
        with signals.operation_scope(signals.OperationOrigin("first")):
            lease = tools.edit_begin(session, "scene", {"documentId": 1, "kind": kind})
        with signals.operation_scope(signals.OperationOrigin("second")):
            for call in calls:
                with pytest.raises(BridgeError) as error:
                    call()
                assert error.value.code == "CONFLICT"
        with signals.operation_scope(signals.OperationOrigin("first")):
            tools.edit_finish(session, lease["leaseId"])
    assert world.actors[0].visible


def _two_actors(world):
    world.actors.append(NS(id=3, guid="wolf", name="Wolf", transform=transform(), visible=True))
    return [
        dict(kind="actor.set", actor=2, guid="box", property="transform.position.0", expected=0, value=3),
        dict(kind="actor.set", actor=2, guid="box", property="transform.scale.1", expected=1, value=2),
        dict(kind="actor.set", actor=3, guid="wolf", property="name", expected="Wolf", value="Alpha"),
        dict(kind="actor.set", actor=3, guid="wolf", property="visible", expected=True, value=False),
    ]


def test_batch_guarded_history_and_logging(world, tmp_path, monkeypatch):
    from shared import project_service
    from shared import signals
    monkeypatch.setattr(project_service, "_project", {"root": tmp_path, "scene": 1})
    edits = _two_actors(world)
    first, second = world.actors
    alice = signals.OperationOrigin("agent-a")
    bob = signals.OperationOrigin("agent-b")
    with signals.operation_scope(alice):
        session = tools.edit_status(1)["session"]
        tx = tools.actor_commit(session, 1, edits)["transactionId"]
        assert first.transform.position.x == 3 and first.transform.scale.y == 2
        assert second.name == "Alpha" and second.visible is False
        status = tools.edit_status(1, 100)
        assert status["active"] == []
        rows = [r for r in status["recent"] if r["transactionId"] == tx]
        assert sum(r["action"] == "edit.begin" for r in rows) == 3
        assert sum(r["action"] == "agent.property" for r in rows) == 4
        assert sum(r["action"] == "edit.end" for r in rows) == 3
    with signals.operation_scope(bob):
        with pytest.raises(BridgeError):
            tools.actor_history(session, 1, tx)
    with signals.operation_scope(alice):
        first.transform.position.z = 77
        first.transform.position.x = 99
        with pytest.raises(BridgeError) as error:
            tools.actor_history(session, 1, tx)
        assert error.value.code == "CONFLICT" and second.visible is False and second.name == "Alpha"
        first.transform.position.x = 3
        tools.actor_history(session, 1, tx)
        assert first.transform.position == vector(0, 0, 77) and first.transform.scale.y == 1
        assert second.visible and second.name == "Wolf"
        second.guid = "new"
        with pytest.raises(BridgeError):
            tools.actor_history(session, 1, tx, redo=True)
        second.guid = "wolf"
        tools.actor_history(session, 1, tx, redo=True)
        assert first.transform.position == vector(3, 0, 77) and not second.visible


def test_batch_rejects_busy_stale_and_duplicate_before_first_write(world, tmp_path, monkeypatch):
    from shared import project_service
    from shared import signals
    monkeypatch.setattr(project_service, "_project", {"root": tmp_path, "scene": 1})
    edits = _two_actors(world)
    with signals.operation_scope(signals.OperationOrigin("user")):
        session = tools.edit_status(1)["session"]
        key = tools.edit_begin(session, "scene", {"documentId": 1, "objectId": 3})["leaseId"]
    with signals.operation_scope(signals.OperationOrigin("agent")):
        with pytest.raises(BridgeError) as error:
            tools.actor_commit(session, 1, edits)
        assert error.value.code == "CONFLICT"
        assert len(tools.edit_status(1)["active"]) == 1
    with signals.operation_scope(signals.OperationOrigin("user")):
        with pytest.raises(BridgeError):
            tools.actor_commit(session, 1, edits, lease_ids=[key])
        tools.edit_finish(session, key)
        for invalid in [edits + [edits[0]], edits[:-1] + [dict(edits[-1], expected=False, value=True)],
                        [dict(edits[0], value=float("inf"))], edits * 9]:
            with pytest.raises(BridgeError):
                tools.actor_commit(session, 1, invalid)
        assert world.actors[0].transform.position.x == 0 and world.actors[1].name == "Wolf"
        assert tools.edit_status(1)["active"] == []


def test_batch_rolls_back_already_written_fields_without_overwriting_foreign_edits(world, tmp_path, monkeypatch):
    from shared import project_service
    from shared import signals
    monkeypatch.setattr(project_service, "_project", {"root": tmp_path, "scene": 1})
    edits = _two_actors(world)
    first = world.actors[0]

    class FailingActor:
        id, guid, name = 3, "wolf", "Wolf"
        interfere = False

        @property
        def visible(self):
            return True

        @visible.setter
        def visible(self, _):
            if self.interfere:
                first.transform.position.x = 44
            raise RuntimeError("injected failure")

    world.actors[1] = FailingActor()
    with signals.operation_scope(signals.OperationOrigin("ui")):
        session = tools.edit_status(1)["session"]
        for interfere in (False, True):
            world.actors[1].interfere = interfere
            with pytest.raises(BridgeError) as error:
                signals.dispatch("editor.scene_commit", dict(session=session, scene=1, commands=edits))
            assert error.value.code == "SERVICE_FAILED"
            assert world.actors[1].name == "Wolf"
            assert first.transform.position.x == (44 if interfere else 0)
            if interfere:
                assert error.value.details["unrestored"]
            assert not tools.edit_status(1)["active"]
        assert not any(row["action"] == "agent.applied" for row in tools.edit_status(1, 100)["recent"])


def test_mcp_batch_history_credential(world, tmp_path, monkeypatch):
    import asyncio
    from shared import project_service
    Client = pytest.importorskip("fastmcp").Client
    from mcp_server.server import build_server
    monkeypatch.setattr(project_service, "_project", {"root": tmp_path, "scene": 1})
    commands = _two_actors(world)

    async def exercise():
        async with Client(build_server()) as client:
            session = (await client.call_tool("edit_status", {"scene": 1})).data["session"]
            args = {"session": session, "scene": 1}
            result = (await client.call_tool("actor_commit", {**args, "commands": commands})).data
            args["transaction_id"] = result["transactionId"]
            if "historyKey" in result:
                denied = await client.call_tool("actor_history", args, raise_on_error=False)
                assert denied.is_error and world.actors[1].name == "Alpha"
                args["history_key"] = result["historyKey"]
            assert (await client.call_tool("actor_history", args)).data["count"] == 4
            assert world.actors[1].name == "Wolf"
            await client.call_tool("actor_history", {**args, "redo": True})
            assert world.actors[1].name == "Alpha"
            if "historyKey" in result:
                assert result["historyKey"] not in (tmp_path / "logs/operations.jsonl").read_text("utf8")

    asyncio.run(exercise())


def test_generated_commands_honor_actor_leases(world, tmp_path, monkeypatch):
    from shared import project_service
    from shared import signals

    class Actor:
        def wave(self, weight=0.5):
            self.weight = weight

        wave.__reflection__ = dict(kind="method", owner="Actor", parameter_types=("double",), return_type="void")
        wave.__metadata__ = {"mcp_scope": "animation"}

    monkeypatch.setattr(project_service, "_project", {"root": tmp_path, "scene": 1})
    native.require().Actor = Actor
    actor = Actor()
    actor.id = 2
    world.actors[:] = [actor]
    by_name = {tool.__name__: tool for tool in tools.registered_tools()}
    wave = by_name["actor_wave"]
    alice = signals.OperationOrigin("a", agent_id="alice")
    bob = signals.OperationOrigin("b", agent_id="bob")
    with signals.operation_scope(alice):
        session = tools.edit_status(1)["session"]
        target = {"documentId": 1, "objectId": 2, "property": "animation"}
        key = tools.edit_begin(session, "scene", target)["leaseId"]
    try:
        with signals.operation_scope(bob), pytest.raises(BridgeError, match=".+"):
            wave(1, 2, weight=0.7)
        assert not hasattr(actor, "weight")
        with signals.operation_scope(alice):
            assert wave(1, 2, lease_id=key) == {"queued": True}
            assert actor.weight == 0.5
            assert any(row["action"] == "actor_wave" for row in tools.edit_status(1)["recent"])
    finally:
        with signals.operation_scope(alice):
            tools.edit_finish(session, key)
