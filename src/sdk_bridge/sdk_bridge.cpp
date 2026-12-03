#include <corona/sdk/bridge.h>

#include <corona/sdk/corona_sdk.h>

#include <corona/systems/ui/dynamic_bridge.h>

#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "sdk_json.h"

namespace Corona::Sdk::Bridge {
namespace {

using Systems::UI::DynamicArgs;
using Systems::UI::DynamicFuncDesc;
using Systems::UI::DynamicValue;
using Systems::UI::JsonText;
using Systems::UI::param;
using Systems::UI::ParamSpec;
using Systems::UI::register_dynamic_function;
using Systems::UI::unregister_dynamic_function;

struct ActorEntry {
    std::uint32_t scene = 0;
    Actor actor;
};

struct CameraEntry {
    std::uint32_t scene = 0;
    Camera camera;
};

struct ModelEntry {
    std::uint32_t scene = 0;
    ModelId model;
    std::string last_state;  ///< 上一次观察到的状态，用于推送状态变化事件
};

struct Tables {
    std::mutex mutex;
    std::uint32_t next_id = 1;
    std::unordered_map<std::uint32_t, Scene> scenes;
    std::unordered_map<std::uint32_t, ActorEntry> actors;
    std::unordered_map<std::uint32_t, CameraEntry> cameras;
    std::unordered_map<std::uint32_t, ModelEntry> models;

    std::uint32_t allocate() { return next_id++; }
};

Tables& tables() {
    static Tables instance;
    return instance;
}

std::vector<std::string> g_registered;

DynamicValue json_result(const Json& value) { return JsonText{value.dump()}; }

void emit_scene_changed(std::uint32_t scene_id) {
#if CORONA_ENABLE_CEF
    Corona::Systems::UI::publish_dynamic_event("scene.changed", Json{{"scene", scene_id}}.dump());
#else
    (void)scene_id;  // no UI transport without CEF
#endif
}

[[noreturn]] void fail(const std::string& message) { throw std::runtime_error(message); }

void check(Status status, const char* what) {
    if (status != Status::Ok) {
        fail(std::string(what) + ": " + to_string(status));
    }
}

template <class T>
T unwrap(Result<T>&& result, const char* what) {
    if (!result) {
        fail(std::string(what) + ": " + to_string(result.status()));
    }
    return std::move(result).value();
}

Scene scene_or_throw(std::uint32_t id) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.scenes.find(id);
    if (found == state.scenes.end() || !found->second) {
        fail("unknown scene " + std::to_string(id));
    }
    return found->second;
}

// 外部（宿主直接调 SDK）创建的 actor 也需要 id：按 ActorId 做惰性登记。
// 前端拿到的 model id 是桥接表里的小整数；SDK 要的是引擎的 64 位 ModelId。
std::uint64_t model_bits_or_throw(std::uint32_t scene_id, std::uint32_t bridge_id) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.models.find(bridge_id);
    if (found == state.models.end() || found->second.scene != scene_id) {
        fail("unknown model " + std::to_string(bridge_id) + " in scene " +
             std::to_string(scene_id));
    }
    return found->second.model.bits;
}
std::uint32_t actor_id_for(std::uint32_t scene_id, const Actor& actor) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    for (const auto& [id, entry] : state.actors) {
        if (entry.scene == scene_id && entry.actor && actor &&
            entry.actor.id().bits == actor.id().bits) {
            return id;
        }
    }
    const std::uint32_t id = state.allocate();
    state.actors.emplace(id, ActorEntry{scene_id, actor});
    return id;
}

std::uint32_t camera_id_for(std::uint32_t scene_id, const Camera& camera) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    for (const auto& [id, entry] : state.cameras) {
        if (entry.scene == scene_id && entry.camera && camera &&
            entry.camera.id().bits == camera.id().bits) {
            return id;
        }
    }
    const std::uint32_t id = state.allocate();
    state.cameras.emplace(id, CameraEntry{scene_id, camera});
    return id;
}

Actor actor_or_throw(std::uint32_t id) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.actors.find(id);
    if (found == state.actors.end() || !found->second.actor) {
        fail("unknown actor " + std::to_string(id));
    }
    return found->second.actor;
}

Camera camera_or_throw(std::uint32_t id) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.cameras.find(id);
    if (found == state.cameras.end() || !found->second.camera) {
        fail("unknown camera " + std::to_string(id));
    }
    return found->second.camera;
}

ModelId model_or_throw(std::uint32_t id) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.models.find(id);
    if (found == state.models.end()) {
        fail("unknown model " + std::to_string(id));
    }
    return found->second.model;
}

void add(std::string name,
         std::vector<ParamSpec> params,
         std::function<DynamicValue(const DynamicArgs&)> callback) {
    const std::string registered_name = name;
    DynamicFuncDesc desc;
    desc.name = std::move(name);
    desc.params = std::move(params);
    desc.callback = std::move(callback);
    if (register_dynamic_function(std::move(desc))) {
        g_registered.push_back(registered_name);
    }
}


Json actor_json(std::uint32_t scene_id, const Actor& actor) {
    const Json info{{"id", actor_id_for(scene_id, actor)},
                    {"guid", actor.guid()},
                    {"name", actor.name()},
                    {"visible", actor.visible()},
                    {"asset", to_json(actor.asset_state())},
                    {"transform", to_json(actor.transform())}};
    return info;
}

}  // namespace

void install() {
    static bool installed = false;
    if (installed) {
        return;
    }
    installed = true;

    // ---- engine ---------------------------------------------------------------
    add("engine.info", {}, [](const DynamicArgs&) {
        Engine& engine = Engine::instance();
        return json_result(Json{{"version", "0.5.0"},
                                {"initialized", static_cast<bool>(engine)},
                                {"should_exit", engine.should_exit()}});
    });

    add("engine.exit", {}, [](const DynamicArgs&) {
        Engine::instance().request_exit();
        return DynamicValue{};
    });

    // ---- scene ----------------------------------------------------------------
    add("scene.list", {}, [](const DynamicArgs&) {
        Json list = Json::array();
        auto& state = tables();
        std::lock_guard<std::mutex> lock(state.mutex);
        for (const auto& [id, scene] : state.scenes) {
            if (!scene) {
                continue;
            }
            list.push_back(Json{{"id", id},
                                {"name", scene.name()},
                                {"enabled", scene.enabled()},
                                {"simulation", scene.simulation_enabled()}});
        }
        return json_result(list);
    });

    add("scene.create", {param<const char*>("name", "")}, [](const DynamicArgs& args) {
        SceneDesc desc{};
        corona_scene_desc_default(&desc);
        desc.name = as_string(args[0]);

        Scene scene = unwrap(Engine::instance().create_scene(desc), "create_scene");

        auto& state = tables();
        std::lock_guard<std::mutex> lock(state.mutex);
        const std::uint32_t id = state.allocate();
        state.scenes.emplace(id, scene);
        return DynamicValue{static_cast<std::int64_t>(id)};
    });

    add("scene.destroy", {param<std::int64_t>("scene")}, [](const DynamicArgs& args) {
        const std::uint32_t id = as_id(args[0]);
        Scene scene;
        {
            auto& state = tables();
            std::lock_guard<std::mutex> lock(state.mutex);
            const auto found = state.scenes.find(id);
            if (found == state.scenes.end()) {
                fail("unknown scene " + std::to_string(id));
            }
            scene = found->second;

            for (auto it = state.actors.begin(); it != state.actors.end();) {
                it = it->second.scene == id ? state.actors.erase(it) : std::next(it);
            }
            for (auto it = state.cameras.begin(); it != state.cameras.end();) {
                it = it->second.scene == id ? state.cameras.erase(it) : std::next(it);
            }
            for (auto it = state.models.begin(); it != state.models.end();) {
                it = it->second.scene == id ? state.models.erase(it) : std::next(it);
            }
            state.scenes.erase(found);
        }
        check(Engine::instance().destroy_scene(scene), "destroy_scene");
        return DynamicValue{};
    });

    add("scene.info", {param<std::int64_t>("scene")}, [](const DynamicArgs& args) {
        const std::uint32_t id = as_id(args[0]);
        Scene scene = scene_or_throw(id);
        const Camera active = scene.active_camera();
        Json info{{"id", id},
                  {"name", scene.name()},
                  {"enabled", scene.enabled()},
                  {"simulation", scene.simulation_enabled()},
                  {"assets", to_json(scene.assets())},
                  {"bounds", to_json(scene.bounds())},
                  {"actors", scene.actor_count()},
                  {"cameras", scene.camera_count()},
                  {"active_camera", active ? Json(static_cast<std::int64_t>(
                                                 camera_id_for(id, active)))
                                           : Json(nullptr)}};
        return json_result(info);
    });

    add("scene.set_name", {param<std::int64_t>("scene"), param<std::string>("name")},
        [](const DynamicArgs& args) {
            check(scene_or_throw(as_id(args[0])).set_name(as_string(args[1])), "set_name");
            return DynamicValue{};
        });

    add("scene.set_enabled",
        {param<std::int64_t>("scene"), param<bool>("enabled")}, [](const DynamicArgs& args) {
            check(scene_or_throw(as_id(args[0])).set_enabled(std::get<bool>(args[1])),
                  "set_enabled");
            return DynamicValue{};
        });

    add("scene.set_simulation_enabled",
        {param<std::int64_t>("scene"), param<bool>("enabled")}, [](const DynamicArgs& args) {
            check(scene_or_throw(as_id(args[0]))
                      .set_simulation_enabled(std::get<bool>(args[1])),
                  "set_simulation_enabled");
            return DynamicValue{};
        });

    add("scene.assets", {param<std::int64_t>("scene")}, [](const DynamicArgs& args) {
        return json_result(to_json(scene_or_throw(as_id(args[0])).assets()));
    });

    add("scene.set_environment",
        {param<std::int64_t>("scene"), param<JsonText>("environment")},
        [](const DynamicArgs& args) {
            check(scene_or_throw(as_id(args[0])).set_environment(environment_from(as_json(args[1]))),
                  "set_environment");
            return DynamicValue{};
        });

    add("scene.environment", {param<std::int64_t>("scene")}, [](const DynamicArgs& args) {
        return json_result(to_json(scene_or_throw(as_id(args[0])).environment()));
    });

    // ---- actor ----------------------------------------------------------------
    add("actor.list", {param<std::int64_t>("scene")}, [](const DynamicArgs& args) {
        const std::uint32_t scene_id = as_id(args[0]);
        Scene scene = scene_or_throw(scene_id);
        Json list = Json::array();
        for (const Actor& actor : scene.actors()) {
            if (actor) {
                list.push_back(actor_json(scene_id, actor));
            }
        }
        return json_result(list);
    });

    add("actor.create",
        {param<std::int64_t>("scene"), param<JsonText>("desc")}, [](const DynamicArgs& args) {
            const std::uint32_t scene_id = as_id(args[0]);
            Scene scene = scene_or_throw(scene_id);

            ActorDesc desc = actor_desc_from(as_json(args[1]));
            if (desc.geometry.has_value() && desc.geometry->model_id != 0) {
                // 句柄回译：前端拿到的是桥接表里的小整数，SDK 要引擎的 64 位 ModelId。
                desc.geometry->model_id = model_bits_or_throw(
                    scene_id, static_cast<std::uint32_t>(desc.geometry->model_id));
            }
            Actor actor = unwrap(scene.create_actor(desc), "create_actor");
            emit_scene_changed(scene_id);
            return DynamicValue{static_cast<std::int64_t>(actor_id_for(scene_id, actor))};
        });

    add("actor.destroy", {param<std::int64_t>("scene"), param<std::int64_t>("actor")},
        [](const DynamicArgs& args) {
            const std::uint32_t scene_id = as_id(args[0]);
            const std::uint32_t actor_id = as_id(args[1]);
            Scene scene = scene_or_throw(scene_id);
            const Actor actor = actor_or_throw(actor_id);
            check(scene.destroy_actor(actor), "destroy_actor");

            auto& state = tables();
            std::lock_guard<std::mutex> lock(state.mutex);
            state.actors.erase(actor_id);
            return DynamicValue{};
        });

    add("actor.info", {param<std::int64_t>("scene"), param<std::int64_t>("actor")},
        [](const DynamicArgs& args) {
            const std::uint32_t scene_id = as_id(args[0]);
            const std::uint32_t actor_id = as_id(args[1]);
            const Actor actor = actor_or_throw(actor_id);
            Json info = actor_json(scene_id, actor);
            info["bounds"] = to_json(actor.bounds());
            info["materials"] = Json::array();
            for (const MaterialOverride& material : actor.material_overrides()) {
                info["materials"].push_back(to_json(material));
            }
            return json_result(info);
        });

    add("actor.set_transform",
        {param<std::int64_t>("scene"), param<std::int64_t>("actor"),
         param<JsonText>("transform")},
        [](const DynamicArgs& args) {
            check(actor_or_throw(as_id(args[1])).set_transform(transform_from(as_json(args[2]))),
                  "set_transform");
            return DynamicValue{};
        });

    add("actor.transform", {param<std::int64_t>("scene"), param<std::int64_t>("actor")},
        [](const DynamicArgs& args) {
            return json_result(to_json(actor_or_throw(as_id(args[1])).transform()));
        });

    add("actor.set_visible",
        {param<std::int64_t>("scene"), param<std::int64_t>("actor"), param<bool>("visible")},
        [](const DynamicArgs& args) {
            check(actor_or_throw(as_id(args[1])).set_visible(std::get<bool>(args[2])),
                  "set_visible");
            return DynamicValue{};
        });

    add("actor.set_name",
        {param<std::int64_t>("scene"), param<std::int64_t>("actor"),
         param<std::string>("name")},
        [](const DynamicArgs& args) {
            check(actor_or_throw(as_id(args[1])).set_name(as_string(args[2])), "set_name");
            return DynamicValue{};
        });

    add("actor.set_materials",
        {param<std::int64_t>("scene"), param<std::int64_t>("actor"),
         param<JsonText>("materials")},
        [](const DynamicArgs& args) {
            const Json list = as_json(args[2]);
            if (!list.is_array()) {
                fail("materials must be an array");
            }
            std::vector<MaterialOverride> overrides;
            overrides.reserve(list.size());
            for (const Json& entry : list) {
                overrides.push_back(material_from(entry));
            }
            check(actor_or_throw(as_id(args[1])).set_material_overrides(overrides),
                  "set_material_overrides");
            return DynamicValue{};
        });

    add("actor.bounds", {param<std::int64_t>("scene"), param<std::int64_t>("actor")},
        [](const DynamicArgs& args) {
            return json_result(to_json(actor_or_throw(as_id(args[1])).bounds()));
        });

    add("actor.asset_state", {param<std::int64_t>("scene"), param<std::int64_t>("actor")},
        [](const DynamicArgs& args) {
            return json_result(to_json(actor_or_throw(as_id(args[1])).asset_state()));
        });

    // ---- camera ---------------------------------------------------------------
    add("camera.list", {param<std::int64_t>("scene")}, [](const DynamicArgs& args) {
        const std::uint32_t scene_id = as_id(args[0]);
        Scene scene = scene_or_throw(scene_id);
        const Camera active = scene.active_camera();
        const std::uint32_t active_id = active ? camera_id_for(scene_id, active) : 0;

        // 桥接表记录了这个场景里通过桥创建的相机；Scene 没有公开枚举接口。
        Json list = Json::array();
        {
            auto& state = tables();
            std::lock_guard<std::mutex> lock(state.mutex);
            for (const auto& [id, entry] : state.cameras) {
                if (entry.scene != scene_id || !entry.camera) {
                    continue;
                }
                const Camera& camera = entry.camera;
                list.push_back(Json{{"id", id},
                                    {"active", id == active_id},
                                    {"pose", to_json(camera.pose())},
                                    {"view", to_json(camera.view())},
                                    {"projection", to_json(camera.projection())}});
            }
        }
        return json_result(list);
    });

    add("camera.create",
        {param<std::int64_t>("scene"), param<JsonText>("desc", JsonText{"{}"})},
        [](const DynamicArgs& args) {
            const std::uint32_t scene_id = as_id(args[0]);
            Scene scene = scene_or_throw(scene_id);
            CameraDesc desc = camera_desc_from(as_json(args[1]));
            Camera camera = unwrap(scene.create_camera(desc), "create_camera");
            return DynamicValue{static_cast<std::int64_t>(camera_id_for(scene_id, camera))};
        });

    add("camera.destroy", {param<std::int64_t>("scene"), param<std::int64_t>("camera")},
        [](const DynamicArgs& args) {
            const std::uint32_t camera_id = as_id(args[1]);
            Scene scene = scene_or_throw(as_id(args[0]));
            check(scene.destroy_camera(camera_or_throw(camera_id)), "destroy_camera");

            auto& state = tables();
            std::lock_guard<std::mutex> lock(state.mutex);
            state.cameras.erase(camera_id);
            return DynamicValue{};
        });

    add("camera.info", {param<std::int64_t>("scene"), param<std::int64_t>("camera")},
        [](const DynamicArgs& args) {
            const Camera camera = camera_or_throw(as_id(args[1]));
            return json_result(Json{{"pose", to_json(camera.pose())},
                                    {"view", to_json(camera.view())},
                                    {"projection", to_json(camera.projection())}});
        });

    add("camera.set_pose",
        {param<std::int64_t>("scene"), param<std::int64_t>("camera"), param<JsonText>("pose")},
        [](const DynamicArgs& args) {
            check(camera_or_throw(as_id(args[1])).set_pose(pose_from(as_json(args[2]))),
                  "set_pose");
            return DynamicValue{};
        });

    add("camera.set_view",
        {param<std::int64_t>("scene"), param<std::int64_t>("camera"), param<JsonText>("view")},
        [](const DynamicArgs& args) {
            check(camera_or_throw(as_id(args[1])).set_view(view_from(as_json(args[2]))),
                  "set_view");
            return DynamicValue{};
        });

    add("camera.set_projection",
        {param<std::int64_t>("scene"), param<std::int64_t>("camera"),
         param<JsonText>("projection")},
        [](const DynamicArgs& args) {
            check(camera_or_throw(as_id(args[1]))
                      .set_projection(projection_from(as_json(args[2]))),
                  "set_projection");
            return DynamicValue{};
        });

    add("camera.set_active",
        {param<std::int64_t>("scene"), param<std::int64_t>("camera")},
        [](const DynamicArgs& args) {
            Scene scene = scene_or_throw(as_id(args[0]));
            check(scene.set_active_camera(camera_or_throw(as_id(args[1]))), "set_active_camera");
            return DynamicValue{};
        });

    // ---- model ----------------------------------------------------------------
    add("model.import",
        {param<std::int64_t>("scene"), param<std::string>("path"),
         param<JsonText>("desc", JsonText{"{}"})},
        [](const DynamicArgs& args) {
            const std::uint32_t scene_id = as_id(args[0]);
            Scene scene = scene_or_throw(scene_id);
            GeometryDesc desc = geometry_from(as_json(args[2]));
            const ModelId model = unwrap(scene.import_model(as_string(args[1]), desc), "import_model");

            auto& state = tables();
            std::lock_guard<std::mutex> lock(state.mutex);
            const std::uint32_t id = state.allocate();
            state.models.emplace(id, ModelEntry{scene_id, model});
            return DynamicValue{static_cast<std::int64_t>(id)};
        });

    add("model.state", {param<std::int64_t>("scene"), param<std::int64_t>("model")},
        [](const DynamicArgs& args) {
            Scene scene = scene_or_throw(as_id(args[0]));
            return json_result(to_json(scene.model_state(model_or_throw(as_id(args[1])))));
        });

    add("model.release", {param<std::int64_t>("scene"), param<std::int64_t>("model")},
        [](const DynamicArgs& args) {
            const std::uint32_t model_id = as_id(args[1]);
            Scene scene = scene_or_throw(as_id(args[0]));
            check(scene.release_model(model_or_throw(model_id)), "release_model");

            auto& state = tables();
            std::lock_guard<std::mutex> lock(state.mutex);
            state.models.erase(model_id);
            return DynamicValue{};
        });
}

void uninstall() {
    for (const std::string& name : g_registered) {
        unregister_dynamic_function(name);
    }
    g_registered.clear();
}

}  // namespace Corona::Sdk::Bridge