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
#include <services/host_services/signal_mailbox.h>

#include <Python.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

// Defined by the nanobind module (`corona_engine_module.cpp`).
extern "C" PyObject* PyInit_CoronaEngine();

namespace {

namespace fs = std::filesystem;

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

std::string read_file(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    std::ostringstream text;
    text << stream.rdbuf();
    return text.str();
}

void write_file(const fs::path& path, const std::string& text) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << text;
}

/// A portable project with one actor and one camera, written where the runtime can find it.
fs::path make_project() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    // The temp directory is not writable in every host; fall back to the working directory
    // before giving up, because the archive needs a real directory either way.
    fs::path base = fs::temp_directory_path();
    std::error_code probe;
    const fs::path claim = base / ("corona-editor-signal-probe-" + std::to_string(stamp));
    fs::create_directories(claim, probe);
    if (probe) {
        std::fprintf(stderr, "[e2e] temp dir is not writable (%s); using the working directory\n",
                     probe.message().c_str());
        base = fs::current_path();
    } else {
        fs::remove_all(claim, probe);
    }
    const fs::path root = base / ("corona-editor-signal-" + std::to_string(stamp));
    fs::create_directories(root / "Assets");
    write_file(root / "assets.manifest.json",
               R"({"format":"corona_scene_assets","version":1,"bundles":[]})");
    write_file(root / "scene.ini",
               "[format]\n"
               "type = corona_scene_folder\n"
               "version = 1\n"
               "\n"
               "[scene]\n"
               "name = Signal World\n"
               "\n"
               "[camera]\n"
               "count = 1\n"
               "active_id = main\n"
               "camera0.id = main\n"
               "camera0.fov = 60\n"
               "\n"
               "[actors]\n"
               "box.name = Box\n"
               "box.actor_guid = g1\n"
               "box.route =\n"
               "box.geometry.position = 1, 2, 3\n"
               "box.visible = true\n");
    return root;
}

/// Run one settled signal the way `host/loop.py` does, minus the nanobind pickup.
bool dispatch(const std::string& name, const std::string& payload, const fs::path& out) {
    const std::string source =
        "import json\n"
        "import project_service  # registers project.open/save/import/close\n"
        "import signals\n"
        "result = signals.dispatch('" + name + "', json.loads('" + payload + "'))\n"
        "open(r'" + out.generic_string() + "', 'w', encoding='utf-8').write(\n"
        "    json.dumps(result, ensure_ascii=False, default=str))\n";
    return run_python(source);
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
    Corona::Sdk::Bridge::register_scene_bridge();
    Corona::Host::Editor::register_editor_bridge();
    // Every exit path must tear the runtime down: a bare return from main leaves the engine's
    // worker threads running into process teardown.
    struct RuntimeGuard {
        ~RuntimeGuard() {
            Corona::Host::Editor::unregister_editor_bridge();
            Corona::Sdk::Bridge::unregister_scene_bridge();
            Corona::Sdk::Engine::instance().shutdown();
        }
    } guard;
    step("bridge installed");

    PyImport_AppendInittab("CoronaEngine", &PyInit_CoronaEngine);
    step("inittab appended");
    PyConfig config;
    PyConfig_InitPythonConfig(&config);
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
    fs::path project;
    try {
        project = make_project();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "[e2e] make_project failed: %s\n", error.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "[e2e] make_project failed with a non-standard exception\n");
        return 1;
    }
    step("project written");
    const fs::path opened = project / "opened.json";
    auto& mailbox = Corona::Host::SignalMailbox::instance();

    // ---- open: the mailbox carries only a name and a path -------------------------------
    const std::uint64_t posted = mailbox.post(
        "project.open", std::string(R"({"path": ")") + project.generic_string() + "\"}");
    CHECK(posted != 0);

    auto request = mailbox.take();
    CHECK(request.has_value());
    if (!request) return 1;
    CHECK(request->id == posted);
    CHECK(request->name == "project.open");
    CHECK(dispatch(request->name, request->payload, opened));
    CHECK(read_file(opened).find("\"scene\"") != std::string::npos);
    mailbox.settle(request->id, true, read_file(opened));

    const auto results = mailbox.drain_results();
    CHECK(results.size() == 1);
    CHECK(results.size() == 1 && results.front().ok);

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

    const fs::path saved = project / "saved.json";
    mailbox.post("project.save", "{}");
    auto save_request = mailbox.take();
    CHECK(save_request.has_value());
    if (!save_request) return 1;
    CHECK(dispatch(save_request->name, save_request->payload, saved));
    mailbox.settle(save_request->id, true, read_file(saved));
    CHECK(mailbox.drain_results().size() == 1);
    CHECK(read_file(project / "scene.ini").find("9, 9, 9") != std::string::npos);

    // ---- close: the service owns the scene it built -------------------------------------
    const fs::path closed = project / "closed.json";
    mailbox.post("project.close", "{}");
    auto close_request = mailbox.take();
    CHECK(close_request.has_value());
    if (close_request) {
        CHECK(dispatch(close_request->name, close_request->payload, closed));
        mailbox.settle(close_request->id, true, read_file(closed));
    }
    CHECK(Engine::instance().scenes().empty());

    fs::remove_all(project);

    if (g_failures == 0) std::printf("SdkEditorSignalTests: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}



