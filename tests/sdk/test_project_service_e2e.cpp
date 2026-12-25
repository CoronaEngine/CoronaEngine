// Project service -> reflected objects -> SDK -> archive round trip.

#include <CoronaEngine.h>
#include <host/plugin_host/plugin_host.h>
#include <host/scene_bridge/scene_bridge.h>
#include <host/script/plugin_runtime.h>

#include <Python.h>

#include <cstdio>
#include <string>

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

void step(const char* what) {
    std::fprintf(stderr, "[e2e] %s\n", what);
    std::fflush(stderr);
}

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
    Corona::Host::PluginContext context{"sdk-editor-test"};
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

bool make_project() {
    return run_python(R"PY(
from pathlib import Path
from tempfile import TemporaryDirectory
import json
import CoronaEngine as ce
from archive.project import create_project

workspace = TemporaryDirectory(prefix="corona-project-service-")
project = Path(workspace.name) / "project"
create_project({"path": str(project), "name": "Signal World"})
manifest = json.loads((project / "project.json").read_text(encoding="utf-8"))
scene_entry = manifest["scenes"][0]
scene_path = project / scene_entry["path"]
state = {
    "schema": "corona.scene/1",
    "id": scene_entry["id"],
    "name": "Signal World",
    "enabled": True,
    "simulation": False,
    "environment": {"gravity": [0, -3, 0], "floor_y": -2},
    "actors": [{
        "actor_guid": "g1", "name": "Box", "route": "", "visible": True, "material": {"overrides": []},
        "geometry": {"position": [1, 2, 3], "rotation": [0, 0, 0], "scale": [1, 1, 1]},
    }],
    "cameras": [{
        "id": "main", "position": [0, 1, -5], "forward": [0, 0, 1],
        "world_up": [0, 1, 0], "fov": 60.0,
    }],
    "active_camera_id": "main",
}
scene_path.write_text(json.dumps(state), encoding="utf-8")

import project_service
import signals

def dispatch(name, payload):
    return signals.dispatch(name, payload)
)PY");
}

}  // namespace

int main() {
    using namespace Corona::Sdk;

    TestPluginRuntime plugin_runtime;
    CHECK(plugin_runtime.installed);

    EngineDesc engine_desc{};
    corona_engine_desc_default(&engine_desc);
    engine_desc.systems = kSystemsScene;
    const Status engine_status = Engine::instance().initialize(engine_desc);
    step("engine initialized");
    CHECK(engine_status == Status::Ok);
    if (engine_status != Status::Ok) return 1;
    // Every exit path must tear the runtime down: a bare return from main leaves the engine's
    // worker threads running into process teardown.
    struct RuntimeGuard {
        ~RuntimeGuard() {
            Corona::Sdk::Bridge::unregister_scene_bridge();
            Corona::Sdk::Engine::instance().shutdown();
        }
    } guard;
    if (!Corona::Sdk::Bridge::register_scene_bridge()) {
        CHECK(false && "register scene bridge");
        return 1;
    }
    step("bridge installed");

    PyImport_AppendInittab("CoronaEngine", &PyInit_CoronaEngine);
    step("inittab appended");
    PyConfig config;
    PyConfig_InitPythonConfig(&config);
    config.optimization_level = 0;  // The embedded checks must run even with PYTHONOPTIMIZE set.
    config.parse_argv = 0;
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
        step("python init failed");
        Py_ExitStatusException(status);
    }
    step("python initialized");
    CHECK(run_python("import sys\nsys.path.insert(0, r'" +
                     std::string{CORONA_TEST_EMBEDDED_PYTHON} + "')\n"));

    step("running python imports");
    if (!make_project()) return 1;
    struct ProjectGuard {
        ~ProjectGuard() { run_python("workspace.cleanup()"); }
    } project_guard;
    step("project written");

    if (!run_python(R"PY(
result = dispatch("project.open", {"path": str(project)})
assert "scene" in result, result
selection = {"scene": result["scene"]}
initial = dispatch("editor.environment.get", selection)
assert not initial["authored_lighting"]
dispatch("editor.environment.set", dict(selection, patch={"sun_intensity": 0}))
updated = dispatch("editor.environment.set", dict(selection, patch={
    "sun_direction": [1, 0.5, 0], "sky_intensity": 175.5}))
assert updated["sun_intensity"] == 0
assert updated == dispatch("editor.environment.get", selection)
from host.reflection_rpc import ReflectionSession
from errors import BridgeError

session = ReflectionSession()
def rpc(op, **params):
    return session.call("reflection." + op, params)

schema = rpc("describe")
assert "engine.scenes" in schema["functions"] and "engine.exit" not in schema["functions"]
assert schema["types"]["Actor"]["properties"]["name"]["writable"]
assert "position" in schema["structures"]["Transform"]
assert "kinematic" in schema["enums"]["BodyType"]
try:
    rpc("invoke", name="engine.create_scene", args=["Invalid"], fields=["_native"])
    raise AssertionError("invalid field accepted")
except BridgeError as exc:
    assert exc.code == "PERMISSION_DENIED"
assert "cameras" not in schema["types"]["Scene"]["properties"]
assert rpc("invoke", name="engine.scenes", fields=["name"]) == [{"name":"Signal World"}]
scene_ref = rpc("invoke", name="scene.get", args=[result["scene"]])
actor_ref, = rpc("get", target=scene_ref, name="actors")
assert rpc("get", target=actor_ref, name="guid") == "g1"
rows = rpc("get", target=scene_ref, name="actors", fields=["id","guid","transform","asset_state"])
assert rows[0]["guid"] == "g1" and len(rows[0]["transform"]["position"]) == 3
actor_key = {"scene": result["scene"], "actor": rows[0]["id"]}
assert rpc("get", target=actor_key, name="guid") == "g1"
other = rpc("invoke", name="engine.create_scene", args=["Other"])
assert rpc("invoke", target=other, name="actor_by_id", args=[actor_key["actor"]]) is None
rpc("invoke", target=other, name="destroy")
assert rpc("batch", calls=[{"op":"get","target":actor_ref,"name":k} for k in ["id","guid"]]) == [rows[0]["id"], "g1"]
assert rpc("invoke",name="scene.sound_count",args=[result["scene"]]) == 0
for denied in (lambda: rpc("invoke", name="engine.exit"),
               lambda: rpc("get",target=scene_ref,name="_native"),
               lambda: rpc("set",target=actor_ref,name="id",value=42),
               lambda: ReflectionSession().call("reflection.get", {"target":actor_ref,"name":"id"})):
    try:
        denied()
        raise AssertionError("unexpected capability")
    except BridgeError:
        pass
rpc("release", target=scene_ref)
try:
    rpc("get", target=scene_ref, name="id")
    raise AssertionError("released reference accepted")
except BridgeError:
    pass
)PY")) return 1;

    // ---- the engine really has the scene and the actor ---------------------------------
    const auto scenes = Engine::instance().scenes();
    CHECK(scenes.size() == 1);
    if (scenes.size() != 1) return 1;
    Scene scene = scenes.front();
    CHECK(scene.name() == "Signal World");
    CHECK(scene.actor_count() == 1);
    Actor actor = scene.actor_by_guid("g1");
    CHECK(static_cast<bool>(actor));

    // ---- a live edit, then save: the archive must carry the new value -------------------
    CHECK(run_python(R"PY(
rpc("set", target=actor_ref, name="transform", value={"position":[9,9,9]})
)PY"));
    for (int frame = 0; frame < 5; ++frame) {
        Engine::instance().tick(0.0);
    }

    CHECK(run_python(R"PY(
dispatch("project.save", {})
manifest = json.loads((project / "project.json").read_text(encoding="utf-8"))
scene_path = project / manifest["scenes"][0]["path"]
state = json.loads(scene_path.read_text(encoding="utf-8"))
actor = next(actor for actor in state["actors"] if actor["actor_guid"] == "g1")
assert actor["geometry"]["position"] == [9, 9, 9], actor
env = state["environment"]
assert env["sun_direction"] == [1, 0.5, 0] and env["sun_intensity"] == 0 and env["sky_intensity"] == 175.5, env
assert env["gravity"] == [0, -3, 0] and env["floor_y"] == -2, env
)PY"));

    // ---- close: the service owns the scene it built -------------------------------------
    CHECK(run_python("dispatch('project.close', {})"));
    CHECK(Engine::instance().scenes().empty());
    CHECK(run_python(R"PY(
try:
    rpc("get", target=actor_ref, name="id")
    raise AssertionError("expired actor accepted")
except BridgeError as exc:
    assert exc.code == "CONTEXT_CHANGED", exc.code

before = ce.scene.revision()
created = rpc("invoke", name="engine.create_scene", args=["Reflection"], fields=["id"])
scene = {"scene":created["id"]}
rpc("set", target=scene, name="enabled", value=False)
assert not rpc("get", target=scene, name="enabled")
rpc("set", target=scene, name="enabled", value=True)
item = rpc("invoke", target=scene, name="create_actor", kwargs={"desc":{"name":"Test","mechanics":{"body":"kinematic"}}},
           fields=["id","name","has_body"])
assert item["name"] == "Test", item
target = dict(scene, actor=item["id"])
assert item["has_body"], item
mechanics = rpc("get", target=target, name="mechanics")
assert mechanics["body"] == "kinematic", mechanics
rpc("set", target=target, name="mechanics", value=mechanics)
assert ce.scene.revision() > before
before = ce.scene.revision()
rpc("invoke", target=target, name="destroy")
assert ce.scene.revision() > before
rpc("invoke", target=scene, name="destroy")
assert not {"scene.set_name","scene.set_enabled","scene.set_simulation_enabled"}.intersection(ce.__reflection__["functions"])
)PY"));

    if (g_failures == 0) std::printf("SdkProjectServiceTests: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}



