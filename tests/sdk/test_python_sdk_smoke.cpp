// End-to-end: the native module's generated namespaces (`CoronaEngine.engine.create_scene(...)`) drive
// the real scene SDK through the same dynamic-function registry the CEF bridge installs.
//
// Exercise MCP tools against the same reflected objects used by the editor.
// This test proves the two halves agree on the wire: arguments, JSON shapes, handles and the
// resulting engine state. It embeds CPython, imports the `CoronaEngine` module exactly as the
// engine's script host does, and runs the namespace calls against a live engine.

#include <CoronaEngine.h>
#include <scene_events.h>
#include <host/plugin_host/plugin_host.h>
#include <reflection/registration.h>
#include <host/script/plugin_runtime.h>

#include <Python.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

// Defined by the nanobind module (`corona_engine_module.cpp`).
extern "C" PyObject* PyInit_CoronaEngine();

namespace {

int g_failures = 0;

void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

bool run_python(const std::string& source) {
    PyObject* main_module = PyImport_AddModule("__main__");
    if (main_module == nullptr) return false;
    PyObject* globals = PyModule_GetDict(main_module);
    PyObject* result = PyRun_String(source.c_str(), Py_file_input, globals, globals);
    if (result == nullptr) {
        PyErr_Print();
        return false;
    }
    Py_DECREF(result);
    return true;
}

struct TestPluginRuntime {
    Corona::Host::PluginContext context{"sdk-python-test"};
    bool installed = false;

    TestPluginRuntime() {
        plugin_environment environment{};
        environment.header.size = sizeof(environment);
        environment.header.version = ABI_VERSION;
        environment.executable_directory = "";
        environment.runtime_root = "";
        environment.editor_directory = "";
        environment.plugin_directory = "";
        installed = Corona::Script::Python::Plugin::install_host_api(
            context.api(), context.token(), &environment);
    }

    ~TestPluginRuntime() {
        if (installed) {
            Corona::Script::Python::Plugin::uninstall_host_api();
        }
    }
};

}  // namespace

int main() {
    using namespace Corona::Sdk;

    TestPluginRuntime plugin_runtime;
    CHECK(plugin_runtime.installed);

    // 1. Live engine with the scene stack, then the SDK reflection registrations.
    EngineDesc engine_desc{};
    corona_engine_desc_default(&engine_desc);
    engine_desc.systems = kSystemsScene;
    const Status engine_status = Engine::instance().initialize(engine_desc);
    CHECK(engine_status == Status::Ok);
    if (engine_status != Status::Ok) return 1;
    Corona::Sdk::SceneReflection::install();

    // 2. Embedded CPython with the engine module registered under its real name.
    PyImport_AppendInittab("CoronaEngine", &PyInit_CoronaEngine);

    PyConfig config;
    PyConfig_InitPythonConfig(&config);
    config.parse_argv = 0;             // the test's own argv is not Python's
    config.install_signal_handlers = 0;
    PyStatus status = PyConfig_SetBytesString(&config, &config.home, CORONA_TEST_PYTHON_HOME);
    if (!PyStatus_Exception(status)) {
        status = PyConfig_SetBytesString(&config, &config.program_name, CORONA_TEST_PYTHON_EXE);
    }
    if (!PyStatus_Exception(status)) {
        status = Py_InitializeFromConfig(&config);
    }
    PyConfig_Clear(&config);
    if (PyStatus_Exception(status)) {
        Py_ExitStatusException(status);
    }

    // 3. The wrapper package lives in the repository tree in a test build.
    std::string bootstrap = "import sys\nsys.path.insert(0, r'" +
                            std::string{CORONA_TEST_EMBEDDED_PYTHON} + "')\n";
    CHECK(run_python(bootstrap));

    // 4. The namespaces the dynamic binding generates, exercised directly (no sdk/ package).
    const char* smoke = R"PY(
import CoronaEngine as ce
import time

def wait_for_transform(read, expected):
    # A tick can consume a pending transform before its published snapshot is visible.
    deadline = time.monotonic() + 1.0
    while (current := read()) != expected:
        if time.monotonic() >= deadline:
            raise AssertionError((current, expected))
        time.sleep(0.002)

import inspect
assert not {"scene.create", "actor.create", "camera.create", "model.import", "engine.info"}.intersection(ce.__reflection__["functions"])
assert inspect.signature(ce.engine.create_scene).parameters["name"].default == ""
assert isinstance(inspect.signature(ce.Scene.create_camera).parameters["desc"].default, ce.CameraDesc)
assert inspect.signature(ce.engine.create_scene).return_annotation is ce.Scene
world = ce.engine.create_scene(name="initial")
assert isinstance(world, ce.Scene)
assert isinstance(ce.engine.state(), ce.EngineState) and ce.engine.state().initialized
assert isinstance(world.environment, ce.Environment)
assert isinstance(world.environment.gravity, ce.Vec3)
assert isinstance(world.assets, ce.AssetSummary)
assert isinstance(world.bounds, ce.Bounds)
assert world.models == [] and world.model(1234) is None
assert world.actors == [] and world.cameras == [] and world.active_camera is None
assert any(s.id == world.id for s in ce.engine.scenes())
world.name = "py-smoke"
sid = world.id
assert ce.scene.get(sid).name == "py-smoke"
assert world.sound_count == 0
assert isinstance(sid, int) and sid > 0, sid
assert not world.has_authored_lighting
world.apply_lighting(world.environment, {
    "directionals": [{"direction": [0, -1, 0], "color": [1, 1, 1]}], "environments": []})
assert world.has_authored_lighting
world.environment = world.environment
assert world.has_authored_lighting
world.apply_lighting(world.environment, {"directionals": [], "environments": []})
assert not world.has_authored_lighting

assert inspect.signature(world.create_actor).return_annotation is ce.Actor
import signals
from host import native
native.install(ce)
with signals.operation_scope(signals.OperationOrigin("sdk-test", transaction_id="outer")):
    actor = world.create_actor(name="box", guid="py-smoke-box")
    try:
        with signals.operation_scope(signals.OperationOrigin("sdk-test", transaction_id="inner")):
            actor.name = "nested"
            raise ValueError()
    except ValueError:
        pass
    actor.name = "py-box"
events = world.changes_since(0)
assert not events.reset_required
assert [e.operation_id for e in events.events if e.guid == "py-smoke-box" and e.kind != "AssetStateChanged"] == ["outer", "inner", "outer"]
assert ce.scene.exchange_operation_id("") == ""
assert world.changes_since(events.sequence).sequence >= events.sequence
assert world.actor_by_guid(actor.guid).name == "py-box"
aid = actor.id
assert isinstance(actor.asset_state, ce.AssetState)
assert isinstance(actor.bounds.min, ce.Vec3)
animation = actor.animation
assert animation.clips == [] and animation.load_status in ("none", "loading", "ready"), animation.load_status
assert ce.AnimationState.__annotations__["clips"] == list[ce.AnimationClipInfo]
assert isinstance(actor.mechanics, ce.MechanicsState)
mechanics = actor.mechanics
assert len(mechanics.lock_linear) == 3
try:
    mechanics.lock_linear = [True]
except (ValueError, TypeError):
    pass
else:
    raise AssertionError("wrong axis count accepted")
assert isinstance(actor.move_state, ce.MoveState)
assert isinstance(actor.move_state.status, ce.Status)
assert actor.guid == "py-smoke-box" and not actor.has_body
assert world.poll_triggers(actor.id) == []
motion = ce.move_input()
assert isinstance(motion, ce.MoveInput) and motion.dt > 0
motion.velocity = ce.vec3(3, 0, 4)
assert motion.velocity.z == 4 and inspect.signature(actor.move).parameters["input"].annotation is ce.MoveInput
sound = ce.sound_desc()
assert isinstance(sound, ce.SoundDesc) and sound.volume == 1 and not sound.loop
trigger = world.create_trigger(actor.id, 1.0, "test")
assert trigger > 0
world.destroy_trigger(trigger)
assert world.actor_by_guid("missing-guid") is None
assert isinstance(world.poll_actor_events(), list)
assert world.actor_count == 1
assert [a.id for a in world.actors] == [actor.id]
assert ce.Scene.__annotations__["actors"] == list[ce.Actor]
assert ce.Scene.__annotations__["active_camera"] == ce.Camera | None
assert isinstance(actor.position, ce.Vec3)
actor.position = ce.vec3(1, 2, 3)
assert (actor.position.x, actor.position.y, actor.position.z) == (1, 2, 3)
pose = ce.transform(position=ce.vec3(2, 3, 4), rotation=ce.rotation(yaw=0.5),
                    scale=ce.vec3(2, 2, 2))
assert isinstance(pose, ce.Transform) and isinstance(pose.rotation, ce.Rotation)
actor.transform = pose
assert actor.transform.position.y == 3 and abs(actor.transform.rotation.yaw - 0.5) < 0.001
actor.rotation = ce.rotation(pitch=0.25)
assert actor.rotation.pitch == 0.25 and actor.transform.scale.z == 2
paint = ce.material(name="paint")
assert isinstance(paint, ce.Material) and paint.roughness is None
paint.roughness = 0.25
paint.metallic = 0.0
paint.double_sided = False
paint.base_color = ce.color(1, 0.5, 0, 1)
actor.set_material(paint)
assert actor.material_count == 1
assert ce.Actor.materials.fget.__annotations__["return"] == list[ce.Material]
assert ce.Material.__annotations__["base_color"] == ce.Color | None
assert ce.Material.__annotations__["roughness"] == float | None
assert ce.Transform.__annotations__["position"] is ce.Vec3
assert ce.Actor.__annotations__["transform"] is ce.Transform
assert actor.materials[0].base_color.g == 0.5
stored = actor.material(0)
assert stored.name == "paint" and stored.roughness == 0.25
assert stored.metallic == 0 and stored.double_sided is False
assert stored.base_color.g == 0.5 and stored.transmission is None
stored.roughness = None
actor.set_material(stored)
assert actor.material(0).roughness is None and actor.material_count == 1
camera = world.create_camera()
assert isinstance(camera, ce.Camera) and world.camera_count == 1
camera.activate()
assert world.active_camera.id == camera.id
eyes = world.cameras
assert [c.id for c in eyes] == [camera.id]
eyes[0].fov = 65.0
assert camera.fov == 65.0
assert isinstance(camera.vision, ce.VisionSettings)
assert isinstance(camera.projection, ce.Projection)
assert isinstance(camera.view, ce.View)
pose = camera.pose
assert isinstance(pose, ce.Pose) and isinstance(pose.position, ce.Vec3)
pose.fov = 51.5
pose.position = ce.vec3(3, 4, 5)
camera.pose = pose
assert camera.fov == 51.5 and camera.position.y == 4
camera.fov = 65.0
assert camera.active
assert world.camera_by_id(camera.id).pose.fov == 65.0
from archive import live
)PY"
R"PY(
assert not hasattr(world, "snapshot") and not hasattr(ce, "SceneSnapshot")
# Inject an intervening SDK edit after enumeration, then check the rejected
# projection never escapes and the next read starts clean.
attempts = []
def read_with_conflict():
    rows = world.actors
    attempts.append(len(rows))
    if len(attempts) == 1:
        actor.name = "retry"
        return "obsolete"
    return rows[0].name
assert native.read_consistent(read_with_conflict) == "retry" and len(attempts) == 2
actor.name = "py-box"
# A camera-only projection must participate without reading world.actors.
seen = []
def read_camera():
    before = camera.fov
    if not seen:
        camera.fov = 68.0
    seen.append((before, camera.pose.fov))
    return before
assert native.read_consistent(read_camera) == 68.0
assert seen == [(65.0, 65.0), (68.0, 68.0)], seen
camera.fov = 65.0
def fail_projection():
    _ = world.actors
    raise ValueError("projection error")
try:
    native.read_consistent(fail_projection)
except ValueError as exc:
    assert str(exc) == "projection error"
else:
    raise AssertionError("projection error was swallowed")
snapshot = native.read_consistent(lambda: live.scene_reads(world))
row = next(r for r in snapshot["actors"] if r["guid"] == actor.guid)
assert "mechanics" not in row
assert row["transform"]["position"] == [2, 3, 4]
material = row["materials"][0]
assert material["base_color"] == [1, 0.5, 0, 1]
assert material["double_sided"] is False and material["metallic"] == 0
assert "roughness" not in material
assert snapshot["active_camera"] == camera.id
assert snapshot["cameras"][0]["pose"]["position"] == [3, 4, 5]
camera.destroy()
def expired(fn):
    try:
        fn()
    except ReferenceError:
        return
    raise AssertionError("stale reference still usable")
expired(lambda: camera.fov)
expired(lambda: eyes[0].id)
assert not world.cameras and world.active_camera is None
assert snapshot["cameras"][0]["pose"]["fov"] == 65.0
assert native.read_consistent(lambda: live.scene_reads(world))["active_camera"] is None
second = ce.engine.create_scene("other")
other = second.id
desc = ce.actor_desc()
assert isinstance(desc, ce.ActorDesc) and desc.visible and desc.geometry is None
desc.name = "child"
desc.visible = False
desc.materials = [paint]
assert desc.materials[0].metallic == 0
tex = ce.material_texture()
tex.resource_id = (1 << 63) + 17
assert tex.uv == [1,0,0,0,1,0,0,0,1]
try:
    tex.uv = [1,2]
except (ValueError, RuntimeError):
    pass
else:
    raise AssertionError("invalid UV accepted")
slot = ce.material_slot()
slot.texture = tex
appearance = ce.principled_desc()
appearance.base_color = slot
desc.appearance = appearance
assert desc.appearance.base_color.texture.uv == tex.uv
assert desc.appearance.base_color.texture.resource_id == (1 << 63) + 17
desc.appearance = None
child = second.create_actor(desc=desc)
ce.engine.flush()
assert not child.visible, (desc.visible, child.visible, child.name)
try:
    child.set_matrix([0.] * 16)
except (ValueError, RuntimeError):
    pass
else:
    raise AssertionError("non-affine matrix accepted")
child.set_matrix([1.,0.,0.,0., 0.,1.,0.,0., 0.,0.,1.,0., 7.,8.,9.,1.])
cam = ce.camera_desc()
pose = cam.pose
pose.fov = 57.0
cam.pose = pose
eye = second.create_camera(cam)
assert eye.fov == 57.0
sound.path = "no.wav"
for wrong_scene in (lambda: world.create_trigger(child.id, 1.0, "bad"),
                    lambda: world.play_sound(sound, child.id)):
    try:
        wrong_scene()
    except RuntimeError:
        pass
    else:
        raise AssertionError("cross-scene handle accepted")
assert world.actor_by_id(child.id) is None and world.camera_by_id(eye.id) is None
assert child.name == "child"
from pathlib import Path
wolf = Path(sys.path[0]).parent / "CoronaEditor/assets/wolf/fbx/Wolf.fbx"
if wolf.is_file():
    model = world.import_model(str(wolf))
    mid = model.id
    assert isinstance(model.state, ce.AssetState)
    assert [m.id for m in world.models] == [mid]
    assert second.model(mid) is None
    borrowed = world.model(mid)
    model.release()
    assert world.model(mid) is None and world.models == []
    expired(lambda: borrowed.state)
assert [x.id for x in world.actors] == [actor.id] and not world.cameras
children = second.actors
second.destroy()
assert all(s.id != other for s in ce.engine.scenes())
expired(lambda: children[0].name)
expired(lambda: child.name)
expired(lambda: eye.fov)
expired(lambda: second.name)
temp = world.create_actor("temp")
temp.destroy()
expired(lambda: temp.name)
assert world.actor_count == 1
import project_service

from mcp_server import tools as mcp
from errors import BridgeError
import json
assert mcp.engine_info()["version"] == ce.engine.state().version
assert [row["id"] for row in mcp.scene_list()["scenes"]] == [sid]
assert mcp.actor_info(sid, aid)["guid"] == actor.guid
test_scene = mcp.scene_create("MCP")
try:
    assert mcp.scene_info(test_scene)["active_camera"] is None
    obj = mcp.actor_create(test_scene, "mcp", "mcp-id", {"scale": [2, 3, 4]})
    mcp.actor_set_transform(test_scene, obj, position=[4, 5, 6])
    mcp.actor_set_visible(test_scene, obj, False)
    cam = mcp.camera_create(test_scene, {"pose": {"position": [3, 2, 1], "fov": 51}})
    mcp.camera_set_pose(test_scene, cam, fov=61)
    mcp.camera_set_view(test_scene, cam, width=640, height=480)
    mcp.camera_set_projection(test_scene, cam, near_plane=0.5, mirrored=True)
    mcp.camera_set_active(test_scene, cam)
    ce.engine.flush()
    wait_for_transform(lambda: mcp.actor_info(test_scene, obj)["transform"]["position"], [4, 5, 6])
    row = mcp.actor_info(test_scene, obj)
    assert row["transform"]["scale"] == [2, 3, 4] and row["transform"]["position"] == [4, 5, 6], row
    assert not row["visible"]
    target = ce.scene.get(test_scene)
    assert row["guid"] == target.actor_by_id(obj).guid
    assert [a["id"] for a in mcp.actor_list(test_scene)["actors"]] == [a.id for a in target.actors]
    camera_row = mcp.camera_info(test_scene, cam)
    assert camera_row["pose"]["position"] == [3, 2, 1] and camera_row["pose"]["fov"] == 61
    assert camera_row["pose"]["fov"] == target.camera_by_id(cam).fov
    assert [c["id"] for c in mcp.camera_list(test_scene)["cameras"]] == [c.id for c in target.cameras]
    assert mcp.scene_info(test_scene)["name"] == target.name
    json.dumps([row, camera_row, mcp.scene_info(test_scene)])
    for fn, obj_id in [(mcp.actor_destroy, obj), (mcp.camera_destroy, cam)]:
        try:
            fn(sid, obj_id)
        except BridgeError as error:
            assert error.code == "SERVICE_FAILED"
        else:
            raise AssertionError("MCP accepted an object from another scene")
    mcp.camera_destroy(test_scene, cam)
    mcp.actor_destroy(test_scene, obj)
    assert mcp.camera_list(test_scene) == {"cameras": []}
    assert mcp.actor_list(test_scene) == {"actors": []}
    if wolf.is_file():
        model_id = mcp.model_import(test_scene, str(wolf), {"scale": 1.0, "import_flags": 0})
        ce.scene.get(test_scene).model(model_id).release()
finally:
    mcp.scene_destroy(test_scene)
payload = {"project_root": "", "scene": {
    "name": "typed-project", "environment": {"gravity": [0, -3, 0]},
    "actors": [{"actor_guid": "typed", "name": "Loaded",
                "transform": {"position": [4, 5, 6], "rotation": [0, 0.5, 0]},
                "material": {"overrides": [{"name": "*", "base_color": [1, 0.5, 0, 1],
                                            "double_sided": False, "metallic": 0}]}}],
    "cameras": [{"id": "a", "fov": 51}, {"id": "b", "fov": 62, "vision": {"denoise": False}}],
    "active_camera_id": "b"}}
built = project_service._build(payload)
loaded = built["world"]
assert loaded.active_camera.id == built["cameras"][1]["camera"]
assert loaded.active_camera.fov == 62 and not loaded.active_camera.vision.denoise
assert loaded.environment.gravity.y == -3
saved = native.read_consistent(lambda: live.scene_reads(loaded))
assert saved["active_camera"] == built["cameras"][1]["camera"]
row = saved["actors"][0]
assert row["transform"]["position"] == [4, 5, 6] and abs(row["transform"]["rotation"]["yaw"] - 0.5) < 0.001
assert row["materials"][0]["double_sided"] is False and row["materials"][0]["metallic"] == 0
# Execute generated Blueprint code against real proxies with no string dispatcher.
import blueprint_codegen, blueprint_runtime
nodes = [
    ("on_start", {}),
    ("set_position", {"ACTOR": "typed", "X": 8, "Y": 2, "Z": 7}),
    ("set_scale", {"ACTOR": "typed", "SX": 2, "SY": 3, "SZ": 4}),
    ("switch_camera", {"CAMERA_INDEX": 0}),
]
graph = {"version": 1,
         "nodes": [{"type": kind, "id": str(i), "fields": fields}
                   for i, (kind, fields) in enumerate(nodes)],
         "edges": [{"id": "e" + str(i), "source": str(i), "sourcePort": "then",
                    "target": str(i + 1), "targetPort": "exec"} for i in range(len(nodes) - 1)]}
module = blueprint_codegen.compile_graph(graph, blueprint_id="bp-load-000001", blueprint_name="Load")
assert module["ok"], module["diagnostics"]
namespace = {}
exec(module["source"], namespace)
context = blueprint_runtime.BlueprintContext(loaded)
namespace["HANDLERS"]["start"][0](context)
ce.engine.flush()
wait_for_transform(lambda: (context.actor("typed").transform.scale.y, context.actor("typed").position.x), (3, 8))
assert loaded.active_camera.id == built["cameras"][0]["camera"]
assert context.actor("absent") is None
loaded.destroy()
expired(lambda: context.actor("typed"))
nested = live.sdk_descriptor(ce, ce.actor_desc(), {
    "geometry": {"model": "asset", "scale": 2.0},
    "mechanics": {"body": "kinematic", "lock_linear": [True, False, True]},
    "appearance": {"base_color": {"texture": {"resource_id": 73, "uv": [2,0,0,0,3,0,0,0,1]}}}})
assert nested.mechanics.body is ce.BodyType.Kinematic and nested.geometry.scale == 2
assert nested.appearance.base_color.texture.resource_id == 73
assert nested.appearance.base_color.texture.uv[4] == 3
doomed = ce.engine.create_scene()
doomed_actor = doomed.create_actor()
doomed.destroy()
expired(lambda: doomed_actor.id)
assert isinstance(aid, int) and aid > 0, aid

info = world.actor_by_id(aid)
assert info.name == "py-box" and info.guid == "py-smoke-box"
assert any(row.id == aid for row in world.actors)
assert info.asset_state in (ce.AssetState.Queued, ce.AssetState.Loading, ce.AssetState.Ready)
assert isinstance(world.environment, ce.Environment)
)PY";
    CHECK(run_python(smoke));

    // 5. The engine really holds what Python asked for: one scene, one actor, by name and guid.
    const auto scenes = Engine::instance().scenes();
    CHECK(scenes.size() == 1);
    if (scenes.size() == 1) {
        Scene scene = scenes.front();
        CHECK(scene.name() == "py-smoke");
        CHECK(scene.actor_count() == 1);
        Actor actor = scene.actor_by_guid("py-smoke-box");
        CHECK(static_cast<bool>(actor));
        if (actor) {
            CHECK(actor.name() == "py-box");
            const auto state = actor.asset_state();
            CHECK(state == AssetState::Queued || state == AssetState::Loading ||
                  state == AssetState::Ready);
        }
        std::vector<std::string> received;
        const auto failing = subscribe_scene(scene, [](const SceneChanges&) { throw 1; });
        const auto listener = subscribe_scene(scene, [&](const SceneChanges& changes) {
            for (const auto& change : changes.events) received.push_back(change.kind);
        });
        CHECK(run_python(R"PY(
from host import scene_events
left, right = [], []
cancel_left = scene_events.subscribe(world.id, lambda batch: left.extend(e.kind for e in batch.events))
cancel_right = scene_events.subscribe(world.id, lambda batch: right.extend(e.kind for e in batch.events))
)PY"));
        CHECK(actor.set_name("broadcast") == Status::Ok);
        Engine::instance().tick(0);
        CHECK(!received.empty() && received.back() == "ActorPropertyChanged");
        CHECK(run_python(R"PY(
scene_events.dispatch()
assert left == right and left.count("ActorPropertyChanged") == 1
cancel_left()
cancel_left()
live_camera = world.create_camera()
)PY"));
        // Simulate a host that missed the entire bounded scene history. The
        // terminal event must survive the reflected inbox and release Python listeners.
        for (int i = 0; i < 1025; ++i) {
            CHECK(actor.set_name(std::to_string(i)) == Status::Ok);
        }
        CHECK(Engine::instance().destroy_scene(scene) == Status::Ok);
        Engine::instance().tick(0);
        CHECK(!received.empty() && received.back() == "SceneReset");
        CHECK(run_python(R"PY(
scene_events.dispatch()
assert "SceneReset" not in left and right[-1] == "SceneReset"
assert not scene_events._listeners
expired(lambda: world.name)
expired(lambda: actor.name)
expired(lambda: live_camera.fov)
)PY"));
    }

    Corona::Sdk::SceneReflection::uninstall();

    // The engine never finalizes the interpreter (the embedded host deliberately skips
    // Py_Finalize too: nanobind statics outlive the interpreter), so this test does the same.
    Engine::instance().shutdown();

    if (g_failures == 0) std::printf("SdkPythonBridgeTests: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
