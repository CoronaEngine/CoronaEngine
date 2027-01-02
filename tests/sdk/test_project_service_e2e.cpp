// Project service -> reflected objects -> SDK -> archive round trip.

#include <CoronaEngine.h>
#include <reflection/host/editor_reflection.h>
#include <reflection/host/json_binding.h>
#include <abi/reflection/api.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <host/plugin_host/plugin_host.h>
#include <reflection/scene/registration.h>
#include <reflection/core/reflection.h>
#include <plugin_runtime.h>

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

// Compare both script bindings to the registered SDK, independently of the ABI conversion.
bool audit_bindings(const nlohmann::json& editor) {
    using namespace Corona::Reflection;
    using Json = nlohmann::json;
    auto& registry = runtime_registry();
    const auto api = registry.snapshot({Access::Api});
    auto type_name = [&](TypeId id) {
        auto type = registry.find_type(id, {Access::Api});
        if (!type) throw std::runtime_error("Unresolved SDK type");
        return type->name;
    };
    auto signature = [&](const FunctionInfo& fn) {
        auto params = Json::array();
        for (const auto& p : fn.params)
            params.push_back({{"type", type_name(p.type)}, {"name", p.name}, {"required", !p.default_value}});
        return Json{{"parameters", params}, {"returnType", type_name(fn.return_type)}};
    };
    Json table = {{"functions", Json::object()}, {"types", Json::object()}};
    for (const auto& [name, fn] : api.functions) table["functions"][name] = signature(*fn);
    for (const auto& [name, t] : api.types) {
        if (t->kind != TypeKind::Structure && t->kind != TypeKind::Enumeration && t->kind != TypeKind::Object)
            continue;
        auto& row = table["types"][name] = Json::object();
        for (const auto& m : t->methods)
            row["methods"][m.name.substr(m.name.rfind('.') + 1)] = signature(m);
        for (const auto& p : t->properties)
            row["properties"][p.name] = {{"type", type_name(p.type)}, {"writable", p.setter.has_value()}};
        for (const auto& f : t->fields) row["fields"][f.name] = type_name(f.type);
        for (const auto& [key, value] : t->values) row["values"][key] = t->enum_bits(value);
    }
    auto binding = Corona::Host::JsonBinding::bind_reflection(*Corona::Reflection::api(ABI_VERSION));
    const auto runtime = binding("describe", Json::object());
    const auto details = binding("describe", {{"includeMetadata", true}});
    // Quote the JSON payloads as strings before embedding them in Python source.
    return run_python("import runpy\n"
                      "audit = runpy.run_path(r'" CORONA_TEST_BINDING_AUDIT "')['audit']\n"
                      "audit(json.loads(" + Json(table.dump()).dump() + "), json.loads(" + Json(editor.dump()).dump() +
                      "), json.loads(" + Json(runtime.dump()).dump() + "), json.loads(" +
                      Json(details.dump()).dump() + "))");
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

from shared import project_service
from shared import signals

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
            Corona::Sdk::SceneReflection::uninstall();
            Corona::Sdk::Engine::instance().shutdown();
        }
    } guard;
    if (!Corona::Sdk::SceneReflection::install()) {
        CHECK(false && "register scene reflection");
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
    using Data = nlohmann::json;
    auto js = Corona::Host::editor_reflection();
    auto denied = [](auto call) {
        try {
            call();
            CHECK(false && "unexpected editor capability");
        } catch (const std::exception&) {}
    };
    try {
        auto schema = js("describe", Data::object());
        CHECK(audit_bindings(schema));
        CHECK(schema["functions"].contains("engine.scenes"));
        CHECK(!schema["functions"].contains("engine.exit"));
        CHECK(schema["types"]["Actor"]["properties"]["name"]["writable"] == true);
        CHECK(schema["types"]["Scene"]["properties"].contains("cameras"));
        CHECK(!schema["types"]["Scene"]["methods"].contains("create_trigger"));
        CHECK(schema["structures"]["Transform"].contains("position"));
        CHECK(schema["tuples"]["Vec3"] == Data::array({"double", "double", "double"}));
        CHECK(schema["tuples"]["Color"].size() == 4);
        auto& bodies = schema["enums"]["BodyType"];
        CHECK(std::find(bodies.begin(), bodies.end(), "kinematic") != bodies.end());
        denied([&] { js("invoke", {{"name", "engine.exit"}}); });
        denied([&] { js("invoke", {{"name", "engine.create_scene"}, {"fields", {"_native"}}}); });
        auto list = js("invoke", {{"name", "engine.scenes"}});
        CHECK(list.size() == 1);
        auto owner = list.at(0);
        auto light = [&](Data patch) {
            js("set", {{"target", owner}, {"name", "environment"}, {"value", patch}});
        };
        for (const auto& patch : std::vector<Data>{Data::object(), {{"gravity", {0, 0, 0}}},
                 {{"sun_intensity", -1}}, {{"sky_intensity", true}}, {{"sky_intensity", 1e39}},
                 {{"sun_direction", {0, 0, 0}}}, {{"sun_direction", {0, 1}}}})
            denied([&] { light(patch); });
        light({{"sun_intensity", 0}});
        light({{"sun_direction", {1, 0.5, 0}}, {"sky_intensity", 175.5}});
        CHECK(js("get", {{"target", owner}, {"name", "environment"}})["sun_intensity"] == 0);
        CHECK(!schema["types"]["Scene"]["methods"].contains("snapshot"));
        CHECK(!schema["structures"].contains("SceneSnapshot"));
        auto ref = js("get", {{"target", owner}, {"name", "actors"}}).at(0);
        auto rows = js("get", {{"target", owner}, {"name", "actors"},
                               {"fields", {"id", "guid", "transform", "asset_state"}}});
        CHECK(rows.at(0)["guid"] == "g1");
        CHECK(rows.at(0)["transform"]["position"].size() == 3);
        auto id = js("get", {{"target", owner}, {"name", "id"}});
        Data key = {{"scene", id}, {"actor", rows.at(0)["id"]}};
        CHECK(js("get", {{"target", key}, {"name", "guid"}}) == "g1");
        CHECK(js("get", {{"target", owner}, {"name", "sound_count"}}) == 0);
        Data read = {{"op", "get"}, {"target", ref}, {"name", "id"}};
        Data guid = {{"op", "get"}, {"target", ref}, {"name", "guid"}};
        CHECK(js("batch", {{"calls", {read, guid}}}) == Data::array({key["actor"], "g1"}));
        auto other = Corona::Host::editor_reflection();
        auto other_scene = other("invoke", {{"name", "engine.scenes"}}).at(0);
        other("get", {{"target", other_scene}, {"name", "actors"}});
        denied([&] { other("get", read); });
        denied([&] { js("set", {{"target", ref}, {"name", "id"}, {"value", 42}}); });
        denied([&] { js("get", {{"target", ref}, {"name", "_native"}}); });
        js("release", {{"target", owner}});
        denied([&] { js("get", {{"target", owner}, {"name", "id"}}); });
        js("set", {{"target", ref}, {"name", "transform"}, {"value", {{"position", {9, 9, 9}}}}});
        auto transform = js("get", {{"target", ref}, {"name", "transform"}});
        CHECK(transform["scale"] == rows.at(0)["transform"]["scale"]);
        // Save immediately, without advancing the engine to publish the edit.
        CHECK(run_python(R"PY(
dispatch("project.save", {})
manifest = json.loads((project / "project.json").read_text(encoding="utf-8"))
scene_path = project / manifest["scenes"][0]["path"]
state = json.loads(scene_path.read_text(encoding="utf-8"))
actor = next(actor for actor in state["actors"] if actor["actor_guid"] == "g1")
assert actor["geometry"]["position"] == [9, 9, 9], actor
assert state["active_camera_id"] == "main", state["cameras"]
env = state["environment"]
assert env["sun_direction"] == [1, 0.5, 0] and env["sun_intensity"] == 0 and env["sky_intensity"] == 175.5, env
assert env["gravity"] == [0, -3, 0] and env["floor_y"] == -2, env
)PY"));

        // ---- close: the service owns the scene it built -------------------------------------
        CHECK(run_python("dispatch('project.close', {})"));
        CHECK(Engine::instance().scenes().empty());
        denied([&] { js("get", read); });
        auto revision = [&] { return js("invoke", {{"name", "scene.revision"}}); };
        auto before = revision();
        auto created = js("invoke", {{"name", "engine.create_scene"}, {"args", {"Reflection"}}, {"fields", {"id"}}});
        Data selected = {{"scene", created.at("id")}};
        js("set", {{"target", selected}, {"name", "enabled"}, {"value", false}});
        CHECK(js("get", {{"target", selected}, {"name", "enabled"}}) == false);
        js("set", {{"target", selected}, {"name", "enabled"}, {"value", true}});
        Data desc = {{"name", "Test"}, {"mechanics", {{"body", "kinematic"}}}};
        auto item = js("invoke", {{"target", selected}, {"name", "create_actor"},
                                  {"kwargs", {{"desc", desc}}}, {"fields", {"id", "name", "has_body"}}});
        const auto created_events = js("invoke", {{"target", selected}, {"name", "changes_since"}, {"args", {0}}});
        CHECK(created_events.at("events").at(0).at("kind") == "ActorCreated");
        CHECK(item["name"] == "Test");
        CHECK(item["has_body"] == true);
        Data target = {{"scene", created.at("id")}, {"actor", item.at("id")}};
        CHECK(js("get", {{"target", target}, {"name", "animation"}})["clips"].is_array());
        Data paint = {{"name", "*"}, {"base_color", {1, 0.25, 0, 1}}, {"metallic", 0.0}};
        js("set", {{"target", target}, {"name", "materials"}, {"value", Data::array({paint})}});
        CHECK(js("get", {{"target", target}, {"name", "materials"}}).at(0)["base_color"][1] == 0.25);
        js("set", {{"target", target}, {"name", "materials"}, {"value", Data::array()}});
        auto camera = js("invoke", {{"target", selected}, {"name", "create_camera"},
                                    {"args", Data::array({Data{{"pose", {{"fov", 50}}}}})}, {"fields", {"id"}}});
        Data cam = {{"scene", selected["scene"]}, {"camera", camera.at("id")}};
        js("invoke", {{"target", cam}, {"name", "activate"}});
        js("set", {{"target", cam}, {"name", "pose"}, {"value", {{"position", {2, 1, 3}}}}});
        CHECK(js("get", {{"target", cam}, {"name", "pose"}})["fov"] == 50);
        CHECK(js("get", {{"target", cam}, {"name", "vision"}}).contains("denoise"));
        js("invoke", {{"target", cam}, {"name", "destroy"}});
        denied([&] { js("get", {{"target", cam}, {"name", "pose"}}); });
        auto mechanics = js("get", {{"target", target}, {"name", "mechanics"}});
        CHECK(mechanics["body"] == "kinematic");
        js("set", {{"target", target}, {"name", "mechanics"}, {"value", mechanics}, {"operationId", "mechanics-test"}});
        const auto changes = js("invoke", {{"target", selected}, {"name", "changes_since"},
                                            {"args", {created_events.at("sequence")}}});
        bool tagged = false;
        for (const auto& event : changes.at("events")) {
            if (event["property"] == "mechanics" && event["operation_id"] == "mechanics-test") tagged = true;
        }
        CHECK(tagged);
        CHECK(revision() > before);
        before = revision();
        js("invoke", {{"target", target}, {"name", "destroy"}});
        CHECK(revision() > before);
        js("invoke", {{"target", selected}, {"name", "destroy"}});
    } catch (const std::exception& e) {
        step(e.what());
        return 1;
    }
    CHECK(run_python(R"PY(
import inspect
assert ce.Status.NotReady.value == 10 and ce.AssetState.Failed.value == 3
assert ce.BodyType.Kinematic.value == 3
assert "model_path" in vars(ce.Actor) and "play_animation" in vars(ce.Actor)
assert "simulation_enabled" in vars(ce.Scene) and "simulation" not in vars(ce.Scene)
assert ce.Actor.name.fset and ce.Actor.position.fset and ce.Camera.pose.fset and ce.Scene.simulation_enabled.fset
assert ce.Actor.guid.fset is None and ce.Scene.actors.fset is None
assert not hasattr(ce.Actor, "set_name") and not hasattr(ce.Camera, "set_pose")
assert ce.Scene.poll_actor_events.__reflection__["kind"] == "method"
assert inspect.signature(ce.Vec3) == inspect.signature(ce.vec3)
assert ce.Vec3(4, z=9).z == 9
assert ce.Transform(position=ce.Vec3(x=8)).position.x == 8
assert ce.Material().name == "*"
assert isinstance(ce.ActorDesc(), ce.ActorDesc)
assert isinstance(ce.Environment(), ce.Environment)
ce.engine.exit()
assert ce.engine.state().should_exit
assert not {"scene.set_name","scene.set_enabled","scene.set_simulation_enabled"}.intersection(ce.__reflection__["functions"])
)PY"));

    if (g_failures == 0) std::printf("SdkProjectServiceTests: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}



