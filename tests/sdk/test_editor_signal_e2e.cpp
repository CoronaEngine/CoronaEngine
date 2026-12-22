// End-to-end: the page posts an editor signal, `embedded_python` opens a project archive and the
// engine builds the scene; a live edit then travels back through `save_project` into the archive.
//
// The mailbox is driven the way the host loop drives it (take, run the handler, settle), but the
// dispatch itself is the real `embedded_python` code - this is the only test that covers the
// whole path: mailbox -> signals -> project_service -> dynamic registry -> SDK -> writer.

#include <CoronaEngine.h>
#include <host/editor_bridge/editor_host.h>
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
        cp_plugin_environment environment{};
        environment.header.size = sizeof(environment);
        environment.header.version = CP_ABI_VERSION;
        environment.executable_directory = "";
        environment.runtime_root = "";
        environment.editor_directory = "";
        environment.plugin_directory = "";
        environment.config_json = "{}";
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

workspace = TemporaryDirectory(prefix="corona-editor-signal-")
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
    posted = ce.editor.signal(name, json.dumps(payload))
    assert isinstance(posted, int) and posted > 0, posted
    request_id, request_name, request_payload = ce.signal_take()
    assert (request_id, request_name) == (posted, name)
    result = signals.dispatch(request_name, json.loads(request_payload))
    ce.signal_settle(request_id, True, json.dumps(result, ensure_ascii=False, default=str))
    results = ce.editor.results()
    assert len(results) == 1, results
    assert results[0]["id"] == posted and results[0]["ok"], results
    assert json.loads(results[0]["json"]) == result, results
    assert ce.editor.results() == []
    return result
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
            Corona::Host::Editor::unregister_editor_bridge();
            Corona::Sdk::Bridge::unregister_scene_bridge();
            Corona::Sdk::Engine::instance().shutdown();
        }
    } guard;
    if (!Corona::Sdk::Bridge::register_scene_bridge() ||
        !Corona::Host::Editor::register_editor_bridge()) {
        CHECK(false && "register scene and editor bridges");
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
    Transform moved{};
    moved.position = {9.0f, 9.0f, 9.0f};
    moved.scale = {1.0f, 1.0f, 1.0f};
    CHECK(actor.set_transform(moved) == Status::Ok);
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
)PY"));

    // ---- close: the service owns the scene it built -------------------------------------
    CHECK(run_python("dispatch('project.close', {})"));
    CHECK(Engine::instance().scenes().empty());

    if (g_failures == 0) std::printf("SdkEditorSignalTests: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}



