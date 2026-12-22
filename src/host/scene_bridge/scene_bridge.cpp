#include "scene_bridge.h"

#include <CoronaEngine.h>

#include <resource/resource_manager.h>

#include <horizon/core/logging.h>

#include <services/events/dynamic_events.h>
#include <services/reflection/reflection.h>

#include <cmath>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "sdk_json.h"
#include "sdk_schema.h"

namespace Corona::Sdk::Bridge {
namespace {

using Reflection::JsonText;

struct ActorEventState {
    bool asset_ready{false};
    bool animation_finished{false};
};

// The bridge table owns each object. All languages refer to the same entry,
// and erasing an entry expires every outstanding reflected weak reference.
struct Vec3 {
    double x, y, z;

    ktm::fvec3 native() const {
        auto component = [](double v) {
            if (!std::isfinite(v) || std::abs(v) > (std::numeric_limits<float>::max)())
                throw std::invalid_argument("invalid vector component");
            return static_cast<float>(v);
        };
        return {component(x), component(y), component(z)};
    }
};

struct ActorEntry {
    uint32_t scene, id;
    Actor actor;
    ActorEventState events{};

    uint32_t identity() const { return id; }
    std::string name() const { return actor.name(); }
    std::string guid() const { return actor.guid(); }
    bool visible() const { return actor.visible(); }
    Vec3 position() const {
        auto p = actor.transform().position;
        return {p.x, p.y, p.z};
    }
    void rename(const std::string&);
    void show(bool);
    void move(Vec3);
    void destroy();
};

struct CameraEntry {
    uint32_t scene, id;
    Camera camera;

    uint32_t identity() const { return id; }
    double fov() const { return camera.pose().fov; }
    Vec3 position() const {
        auto p = camera.pose().position;
        return {p.x, p.y, p.z};
    }
    void set_fov(double);
    void move(Vec3);
    void activate();
    void destroy();
};

struct SceneEntry {
    uint32_t id;
    Scene scene;

    uint32_t identity() const { return id; }
    std::string name() const { return scene.name(); }
    bool enabled() const { return scene.enabled(); }
    bool simulation() const { return scene.simulation_enabled(); }
    uint64_t actor_count() const { return scene.actor_count(); }
    uint64_t camera_count() const { return scene.camera_count(); }
    void rename(const std::string&);
    void set_enabled(bool);
    void set_simulation(bool);
    std::weak_ptr<ActorEntry> create_actor(const std::string&, const std::string&);
    std::weak_ptr<ActorEntry> actor_by_guid(const std::string&) const;
    std::weak_ptr<CameraEntry> create_camera();
    void destroy();
};

struct ModelEntry {
    std::uint32_t scene = 0;
    ModelId model;
    std::string last_state;  ///< 上一次观察到的状态，用于推送状态变化事件
};

struct Tables {
    std::mutex mutex;
    std::uint32_t next_id = 1;
    std::unordered_map<std::uint32_t, std::shared_ptr<SceneEntry>> scenes;
    std::unordered_map<std::uint32_t, std::shared_ptr<ActorEntry>> actors;
    std::unordered_map<std::uint32_t, std::shared_ptr<CameraEntry>> cameras;
    std::unordered_map<std::uint32_t, ModelEntry> models;

    std::uint32_t allocate() { return next_id++; }
};

Tables& tables() {
    static Tables instance;
    return instance;
}

Reflection::RegistrationResult g_owner;

JsonText json_result(const Json& value) { return JsonText{value.dump()}; }

void emit_scene_changed(std::uint32_t scene_id) {
    Corona::Events::publish_dynamic_event("scene.changed", Json{{"scene", scene_id}}.dump());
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
    if (found == state.scenes.end() || !found->second->scene) {
        fail("unknown scene " + std::to_string(id));
    }
    return found->second->scene;
}

// 外部（宿主直接调 SDK）创建的 actor 也需要 id：按 ActorId 做惰性登记。
// 前端拿到的 model id 是桥接表里的小整数；SDK 要的是引擎的 64 位 ModelId。
std::uint64_t model_bits_or_throw(std::uint32_t scene_id, std::uint32_t bridge_id) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.models.find(bridge_id);
    if (found == state.models.end() || found->second.scene != scene_id) {
        fail("unknown model " + std::to_string(bridge_id) + " in scene " + std::to_string(scene_id));
    }
    return found->second.model.bits;
}
std::uint32_t actor_id_for(std::uint32_t scene_id, const Actor& actor) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    for (const auto& [id, entry] : state.actors) {
        if (entry->scene == scene_id && entry->actor && actor &&
            entry->actor.id().bits == actor.id().bits) {
            return id;
        }
    }
    const std::uint32_t id = state.allocate();
    state.actors.emplace(id, std::make_shared<ActorEntry>(scene_id, id, actor));
    return id;
}

std::uint32_t camera_id_for(std::uint32_t scene_id, const Camera& camera) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    for (const auto& [id, entry] : state.cameras) {
        if (entry->scene == scene_id && entry->camera && camera &&
            entry->camera.id().bits == camera.id().bits) {
            return id;
        }
    }
    const std::uint32_t id = state.allocate();
    state.cameras.emplace(id, std::make_shared<CameraEntry>(scene_id, id, camera));
    return id;
}

Actor actor_or_throw(std::uint32_t id, std::uint32_t scene) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.actors.find(id);
    if (found == state.actors.end() || !found->second->actor ||
        found->second->scene != scene) {
        fail("unknown actor " + std::to_string(id));
    }
    return found->second->actor;
}

Camera camera_or_throw(std::uint32_t id, std::uint32_t scene) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.cameras.find(id);
    if (found == state.cameras.end() || !found->second->camera ||
        found->second->scene != scene) {
        fail("unknown camera " + std::to_string(id));
    }
    return found->second->camera;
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

Json actor_json(std::uint32_t scene_id, const Actor& actor) {
    const Json info{{"id", actor_id_for(scene_id, actor)},
                    {"guid", actor.guid()},
                    {"route", actor.model_path()},
                    {"name", actor.name()},
                    {"visible", actor.visible()},
                    {"has_body", actor.has_body()},
                    {"asset", to_json(actor.asset_state())},
                    {"transform", to_json(actor.transform())}};
    return info;
}

// ============================================================================
// Handlers decode SDK payloads after reflection validates the wire types.
// ============================================================================

// The published script signatures accept int64. ID bounds are a scene-domain
// error, distinct from a missing or mistyped argument in the language bridges.
std::uint32_t checked_id(std::int64_t value) {
    if (!std::in_range<std::uint32_t>(value)) fail("id is out of range");
    return static_cast<std::uint32_t>(value);
}

JsonText do_engine_info() {
    Engine& engine = Engine::instance();
    return json_result(Json{{"version", "0.5.0"},
                            {"initialized", static_cast<bool>(engine)},
                            {"should_exit", engine.should_exit()}});
}

void do_engine_exit() { Engine::instance().request_exit(); }

void do_engine_flush() { check(Engine::instance().flush(), "flush"); }

std::int64_t do_texture_import(const std::string& path) {
    try {
        const auto id =
            Corona::Resource::ResourceManager::get_instance().import_sync(std::filesystem::u8path(path));
        return static_cast<std::int64_t>(id);
    } catch (const std::exception& error) {
        fail(std::string("texture.import: ") + error.what());
    }
}

JsonText do_scene_list() {
    Json list = Json::array();
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    for (const auto& [id, entry] : state.scenes) {
        const auto& scene = entry->scene;
        if (!scene) {
            continue;
        }
        list.push_back(Json{{"id", id},
                            {"name", scene.name()},
                            {"enabled", scene.enabled()},
                            {"simulation", scene.simulation_enabled()}});
    }
    return json_result(list);
}

std::int64_t do_scene_create(const std::string& name) {
    SceneDesc desc{};
    corona_scene_desc_default(&desc);
    desc.name = name;

    Scene scene = unwrap(Engine::instance().create_scene(desc), "create_scene");

    auto& state = tables();
    std::uint32_t id;
    {
        std::lock_guard lock(state.mutex);
        id = state.allocate();
        state.scenes.emplace(id, std::make_shared<SceneEntry>(id, scene));
    }
    // The editor keeps its own scene list; tell it a scene exists now instead of making the user
    // hit refresh.
    emit_scene_changed(id);
    return static_cast<std::int64_t>(id);
}

void do_scene_destroy(std::int64_t raw_id) {
    const auto id = checked_id(raw_id);
    Scene scene;
    {
        auto& state = tables();
        std::lock_guard<std::mutex> lock(state.mutex);
        const auto found = state.scenes.find(id);
        if (found == state.scenes.end()) {
            fail("unknown scene " + std::to_string(id));
        }
        scene = found->second->scene;

        for (auto it = state.actors.begin(); it != state.actors.end();) {
            it = it->second->scene == id ? state.actors.erase(it) : std::next(it);
        }
        for (auto it = state.cameras.begin(); it != state.cameras.end();) {
            it = it->second->scene == id ? state.cameras.erase(it) : std::next(it);
        }
        for (auto it = state.models.begin(); it != state.models.end();) {
            it = it->second.scene == id ? state.models.erase(it) : std::next(it);
        }
        state.scenes.erase(found);
    }
    check(Engine::instance().destroy_scene(scene), "destroy_scene");
    emit_scene_changed(id);
}

std::int64_t do_scene_create_trigger(std::int64_t raw_scene_id, std::int64_t raw_actor, double radius,
                                     const std::string& name) {
    const auto scene_id = checked_id(raw_scene_id);
    const auto actor = checked_id(raw_actor);
    Scene scene = scene_or_throw(scene_id);
    Actor target = actor_or_throw(actor, scene_id);
    const auto id =
        unwrap(scene.create_trigger(target, static_cast<float>(radius), name), "create_trigger");
    return static_cast<std::int64_t>(id);
}

void do_scene_destroy_trigger(std::int64_t raw_scene_id, std::int64_t id) {
    const auto scene_id = checked_id(raw_scene_id);
    check(scene_or_throw(scene_id).destroy_trigger(static_cast<TriggerId>(id)), "destroy_trigger");
}

JsonText do_scene_poll_triggers(std::int64_t raw_scene_id, std::int64_t raw_observer) {
    const auto scene_id = checked_id(raw_scene_id);
    const auto observer = checked_id(raw_observer);
    Scene scene = scene_or_throw(scene_id);
    Actor actor = actor_or_throw(observer, scene_id);
    Json list = Json::array();
    for (const auto& event : scene.poll_triggers(actor)) {
        list.push_back(Json{{"id", event.id},
                            {"name", event.name},
                            {"target", event.target},
                            {"entered", event.entered}});
    }
    return json_result(list);
}

JsonText do_scene_info(std::int64_t raw_id) {
    const auto id = checked_id(raw_id);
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
              {"active_camera",
               active ? Json(static_cast<std::int64_t>(camera_id_for(id, active))) : Json(nullptr)}};
    return json_result(info);
}

void do_scene_set_name(std::int64_t raw_scene, const std::string& name) {
    const auto scene = checked_id(raw_scene);
    check(scene_or_throw(scene).set_name(name), "set_name");
}

void do_scene_set_enabled(std::int64_t raw_scene, bool enabled) {
    const auto scene = checked_id(raw_scene);
    check(scene_or_throw(scene).set_enabled(enabled), "set_enabled");
}

void do_scene_set_simulation_enabled(std::int64_t raw_scene, bool enabled) {
    const auto scene = checked_id(raw_scene);
    check(scene_or_throw(scene).set_simulation_enabled(enabled), "set_simulation_enabled");
}

JsonText do_scene_assets(std::int64_t raw_scene) {
    const auto scene = checked_id(raw_scene);
    return json_result(to_json(scene_or_throw(scene).assets()));
}

void do_scene_set_environment(std::int64_t raw_scene, const JsonText& payload) {
    const auto scene = checked_id(raw_scene);
    const auto desc = Json::parse(payload.text);
    if (!desc.is_object()) fail("environment must be an object");
    const auto lighting = desc.find("authored_lighting");
    const auto text = lighting == desc.end() ? std::string{} : lighting->dump();
    check(scene_or_throw(scene).set_environment(environment_from(desc), text), "set_environment");
}

JsonText do_scene_environment(std::int64_t raw_scene) {
    const auto scene = checked_id(raw_scene);
    return json_result(to_json(scene_or_throw(scene).environment()));
}

// Audio: the JSON desc mirrors SoundDesc, but `source` is a bridge actor id that must be
// translated to the SDK's ActorId before playback.
std::int64_t do_scene_play_sound(std::int64_t raw_scene_id, const JsonText& payload) {
    const auto scene_id = checked_id(raw_scene_id);
    const auto desc = Json::parse(payload.text);
    Scene scene = scene_or_throw(scene_id);
    if (!desc.is_object()) fail("sound desc must be an object");

    SoundDesc sound{};
    corona_sound_desc_default(&sound);
    if (const auto it = desc.find("path"); it != desc.end()) {
        sound.path = it->get<std::string>();
    }
    if (sound.path.empty()) fail("sound.path is required");
    if (const auto it = desc.find("volume"); it != desc.end()) {
        sound.volume = it->get<float>();
    }
    if (const auto it = desc.find("loop"); it != desc.end()) {
        sound.loop = it->get<bool>();
    }
    if (const auto it = desc.find("source"); it != desc.end() && !it->is_null()) {
        const std::int64_t source = it->get<std::int64_t>();
        if (source < 0 || static_cast<std::uint64_t>(source) > 0xFFFFFFFFull) {
            fail("sound.source is out of range");
        }
        if (source != 0) {
            sound.source = actor_or_throw(static_cast<std::uint32_t>(source), scene_id).id();
        }
    }

    const SoundId id = unwrap(scene.play_sound(sound), "play_sound");
    return static_cast<std::int64_t>(id.bits);
}

void do_scene_stop_sound(std::int64_t raw_scene_id, std::int64_t sound_bits) {
    const auto scene_id = checked_id(raw_scene_id);
    Scene scene = scene_or_throw(scene_id);
    check(scene.stop_sound(SoundId{static_cast<std::uint64_t>(sound_bits)}), "stop_sound");
}

std::int64_t do_scene_sound_count(std::int64_t raw_scene_id) {
    const auto scene_id = checked_id(raw_scene_id);
    return static_cast<std::int64_t>(scene_or_throw(scene_id).sound_count());
}

std::int64_t do_scene_request_screenshot(std::int64_t raw_scene_id, const JsonText& payload) {
    const auto scene_id = checked_id(raw_scene_id);
    const auto desc = Json::parse(payload.text);
    Scene scene = scene_or_throw(scene_id);
    if (!desc.is_object()) fail("screenshot desc must be an object");

    ScreenshotDesc shot{};
    corona_screenshot_desc_default(&shot);
    if (const auto it = desc.find("path"); it != desc.end()) shot.path = it->get<std::string>();
    if (const auto it = desc.find("camera"); it != desc.end() && !it->is_null()) {
        const std::int64_t camera = it->get<std::int64_t>();
        if (camera < 0 || static_cast<std::uint64_t>(camera) > 0xFFFFFFFFull) {
            fail("screenshot.camera is out of range");
        }
        if (camera != 0) {
            shot.camera = camera_or_throw(static_cast<std::uint32_t>(camera), scene_id).id();
        }
    }
    if (const auto it = desc.find("render_frames"); it != desc.end()) {
        shot.render_frames = it->get<unsigned>();
    }
    if (const auto it = desc.find("warmup_frames"); it != desc.end()) {
        shot.warmup_frames = it->get<unsigned>();
    }
    if (const auto it = desc.find("timings_path"); it != desc.end()) {
        shot.timings_path = it->get<std::string>();
    }

    const ScreenshotId id = unwrap(scene.request_screenshot(shot), "request_screenshot");
    return static_cast<std::int64_t>(id.bits);
}

JsonText do_scene_screenshot_state(std::int64_t raw_scene_id, std::int64_t screenshot_bits) {
    const auto scene_id = checked_id(raw_scene_id);
    Scene scene = scene_or_throw(scene_id);
    const ScreenshotState state =
        scene.screenshot_state(ScreenshotId{static_cast<std::uint64_t>(screenshot_bits)});
    if (state.status == Status::StaleHandle) fail("screenshot id is stale");
    return json_result(Json{
        {"done", state.done},
        {"ok", state.ok},
        {"status", Corona::Sdk::to_string(state.status)},
        {"path", state.path},
    });
}

JsonText do_scene_poll_actor_events(std::int64_t raw_scene) {
    const auto scene = checked_id(raw_scene);
    Json list = Json::array();
    std::lock_guard<std::mutex> lock(tables().mutex);
    for (auto& [id, entry] : tables().actors) {
        if (entry->scene != scene || !entry->actor) continue;
        const std::string guid = entry->actor.guid();
        if (guid.empty()) continue;
        const auto asset = entry->actor.asset_state();
        const auto animation = entry->actor.animation_state();
        auto& state = entry->events;
        const bool asset_ready = asset == Corona::Sdk::AssetState::Ready;
        if (asset_ready && !state.asset_ready) {
            list.push_back(Json{{"target", guid}, {"kind", "asset_ready"}});
        }
        state.asset_ready = asset_ready;
        if (!animation.current_clip.empty() && animation.finished && !state.animation_finished) {
            list.push_back(
                Json{{"target", guid}, {"kind", "animation_end"}, {"clip", animation.current_clip}});
        }
        state.animation_finished = animation.finished;
    }
    return json_result(list);
}

JsonText do_actor_list(std::int64_t raw_scene_id) {
    const auto scene_id = checked_id(raw_scene_id);
    Scene scene = scene_or_throw(scene_id);
    Json list = Json::array();
    for (const Actor& actor : scene.actors()) {
        if (actor) {
            list.push_back(actor_json(scene_id, actor));
        }
    }
    return json_result(list);
}

uint32_t create_actor_entry(uint32_t scene_id, ActorDesc desc) {
    Scene scene = scene_or_throw(scene_id);

    if (desc.geometry.has_value() && desc.geometry->model_id != 0) {
        // 句柄回译：前端拿到的是桥接表里的小整数，SDK 要引擎的 64 位 ModelId。
        desc.geometry->model_id =
            model_bits_or_throw(scene_id, static_cast<std::uint32_t>(desc.geometry->model_id));
    }
    Actor actor = unwrap(scene.create_actor(desc), "create_actor");
    emit_scene_changed(scene_id);
    return actor_id_for(scene_id, actor);
}

std::int64_t do_actor_create(std::int64_t raw_scene_id, const JsonText& payload) {
    return create_actor_entry(checked_id(raw_scene_id), decode_json<ActorDesc>(Json::parse(payload.text)));
}

void do_actor_destroy(std::int64_t raw_scene_id, std::int64_t raw_actor_id) {
    const auto scene_id = checked_id(raw_scene_id);
    const auto actor_id = checked_id(raw_actor_id);
    Scene scene = scene_or_throw(scene_id);
    const Actor actor = actor_or_throw(actor_id, scene_id);
    check(scene.destroy_actor(actor), "destroy_actor");

    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.actors.erase(actor_id);
}

JsonText do_actor_info(std::int64_t raw_scene_id, std::int64_t raw_actor_id) {
    const auto scene_id = checked_id(raw_scene_id);
    const auto actor_id = checked_id(raw_actor_id);
    const Actor actor = actor_or_throw(actor_id, scene_id);
    Json info = actor_json(scene_id, actor);
    info["bounds"] = to_json(actor.bounds());
    info["materials"] = Json::array();
    for (const MaterialOverride& material : actor.material_overrides()) {
        info["materials"].push_back(to_json(material));
    }
    return json_result(info);
}

void do_actor_set_transform(std::int64_t raw_scene, std::int64_t raw_actor, const JsonText& payload) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    const auto transform = decode_json<Transform>(Json::parse(payload.text));
    check(actor_or_throw(actor, scene).set_transform(transform), "set_transform");
}

void do_actor_set_matrix(std::int64_t raw_scene, std::int64_t raw_actor, const JsonText& payload) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    const auto values = Json::parse(payload.text);
    if (!values.is_array() || values.size() != 16) {
        fail("expected a 16-element column-major matrix");
    }
    ktm::fmat4x4 matrix;
    for (int i = 0; i < 16; ++i) {
        if (!values[i].is_number() || !std::isfinite(values[i].get<float>())) {
            fail("matrix entries must be finite numbers");
        }
        matrix[i / 4][i % 4] = values[i].get<float>();
    }
    if (matrix[0][3] != 0.f || matrix[1][3] != 0.f || matrix[2][3] != 0.f || matrix[3][3] != 1.f) {
        fail("expected an affine matrix");
    }
    check(actor_or_throw(actor, scene).set_matrix(matrix), "set_matrix");
}

JsonText do_actor_transform(std::int64_t raw_scene, std::int64_t raw_actor) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    return json_result(to_json(actor_or_throw(actor, scene).transform()));
}

void do_actor_set_visible(std::int64_t raw_scene, std::int64_t raw_actor, bool visible) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    check(actor_or_throw(actor, scene).set_visible(visible), "set_visible");
}

void do_actor_set_name(std::int64_t raw_scene, std::int64_t raw_actor, const std::string& name) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    check(actor_or_throw(actor, scene).set_name(name), "set_name");
}

void do_actor_set_materials(std::int64_t raw_scene, std::int64_t raw_actor, const JsonText& payload) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    const auto materials = Json::parse(payload.text);
    if (!materials.is_array()) {
        fail("materials must be an array");
    }
    std::vector<MaterialOverride> overrides;
    overrides.reserve(materials.size());
    for (const Json& entry : materials) {
        overrides.push_back(material_from(entry));
    }
    check(actor_or_throw(actor, scene).set_material_overrides(overrides), "set_material_overrides");
}

JsonText do_actor_bounds(std::int64_t raw_scene, std::int64_t raw_actor) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    return json_result(to_json(actor_or_throw(actor, scene).bounds()));
}

JsonText do_actor_asset_state(std::int64_t raw_scene, std::int64_t raw_actor) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    return json_result(to_json(actor_or_throw(actor, scene).asset_state()));
}

JsonText do_actor_animation_state(std::int64_t raw_scene, std::int64_t raw_actor) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    return json_result(to_json(actor_or_throw(actor, scene).animation_state()));
}

JsonText do_actor_mechanics(std::int64_t raw_scene, std::int64_t raw_actor) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    return json_result(to_json(actor_or_throw(actor, scene).mechanics()));
}

void do_actor_set_mechanics(std::int64_t raw_scene, std::int64_t raw_actor, const JsonText& payload) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    const auto state = decode_json<MechanicsState>(Json::parse(payload.text));
    check(actor_or_throw(actor, scene).set_mechanics(state), "set_mechanics");
}

void do_actor_move(std::int64_t raw_scene, std::int64_t raw_actor, const JsonText& payload) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    const auto input = Json::parse(payload.text);
    if (!input.is_object()) fail("move input must be an object");
    MoveInput move{};
    if (const auto it = input.find("velocity"); it != input.end()) {
        if (!it->is_array() || it->size() != 3) fail("move.velocity must be [x,y,z]");
        move.velocity = ktm::fvec3{(*it)[0].get<float>(), (*it)[1].get<float>(), (*it)[2].get<float>()};
    }
    if (const auto it = input.find("dt"); it != input.end()) move.dt = it->get<float>();
    if (const auto it = input.find("jump"); it != input.end()) move.jump = it->get<bool>();
    if (const auto it = input.find("turn"); it != input.end()) move.turn = it->get<bool>();
    if (const auto it = input.find("facing"); it != input.end()) move.facing = it->get<float>();
    check(actor_or_throw(actor, scene).move(move), "move");
}

JsonText do_actor_move_state(std::int64_t raw_scene, std::int64_t raw_actor) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    const MoveState state = actor_or_throw(actor, scene).move_state();
    return json_result(Json{
        {"valid", state.valid},
        {"in_flight", state.in_flight},
        {"status", Corona::Sdk::to_string(state.status)},
        {"grounded", state.grounded},
        {"ceiling", state.ceiling},
        {"collided", state.collided},
        {"position", {state.position.x, state.position.y, state.position.z}},
        {"normal", {state.normal.x, state.normal.y, state.normal.z}},
        {"rotation", {state.rotation.x, state.rotation.y, state.rotation.z}},
    });
}

void do_actor_set_foot_plant(std::int64_t raw_scene, std::int64_t raw_actor, const std::string& bone,
                             std::int64_t chain_length, double damping, double weight_decay) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    if (chain_length < 0 || chain_length > 64) fail("chain_length is out of range");
    check(actor_or_throw(actor, scene).set_foot_plant(bone, static_cast<int>(chain_length),
                                               static_cast<float>(damping),
                                               static_cast<float>(weight_decay)),
          "set_foot_plant");
}

void do_actor_clear_foot_plant(std::int64_t raw_scene, std::int64_t raw_actor, const std::string& bone) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    check(actor_or_throw(actor, scene).clear_foot_plant(bone), "clear_foot_plant");
}

void do_actor_play_animation(std::int64_t raw_scene, std::int64_t raw_actor, const std::string& clip,
                             double blend_seconds) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    check(actor_or_throw(actor, scene).play_animation(clip, static_cast<float>(blend_seconds)),
          "play_animation");
}

void do_actor_pause_animation(std::int64_t raw_scene, std::int64_t raw_actor, bool paused) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    check(actor_or_throw(actor, scene).pause_animation(paused), "pause_animation");
}

void do_actor_stop_animation(std::int64_t raw_scene, std::int64_t raw_actor) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    check(actor_or_throw(actor, scene).stop_animation(), "stop_animation");
}

void do_actor_set_animation_speed(std::int64_t raw_scene, std::int64_t raw_actor, double speed) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    check(actor_or_throw(actor, scene).set_animation_speed(static_cast<float>(speed)), "set_animation_speed");
}

void do_actor_set_animation_loop(std::int64_t raw_scene, std::int64_t raw_actor, bool loop) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    check(actor_or_throw(actor, scene).set_animation_loop(loop), "set_animation_loop");
}

JsonText do_camera_list(std::int64_t raw_scene_id) {
    const auto scene_id = checked_id(raw_scene_id);
    Scene scene = scene_or_throw(scene_id);
    const Camera active = scene.active_camera();
    const std::uint32_t active_id = active ? camera_id_for(scene_id, active) : 0;

    // 桥接表记录了这个场景里通过桥创建的相机；Scene 没有公开枚举接口。
    Json list = Json::array();
    {
        auto& state = tables();
        std::lock_guard<std::mutex> lock(state.mutex);
        for (const auto& [id, entry] : state.cameras) {
            if (entry->scene != scene_id || !entry->camera) {
                continue;
            }
            const Camera& camera = entry->camera;
            list.push_back(Json{{"id", id},
                                {"active", id == active_id},
                                {"pose", to_json(camera.pose())},
                                {"view", to_json(camera.view())},
                                {"projection", to_json(camera.projection())}});
        }
    }
    return json_result(list);
}

uint32_t create_camera_entry(uint32_t scene_id, const CameraDesc& desc) {
    Scene scene = scene_or_throw(scene_id);
    Camera camera = unwrap(scene.create_camera(desc), "create_camera");
    return camera_id_for(scene_id, camera);
}

std::int64_t do_camera_create(std::int64_t raw_scene_id, const JsonText& payload) {
    return create_camera_entry(checked_id(raw_scene_id), decode_json<CameraDesc>(Json::parse(payload.text)));
}

void do_camera_destroy(std::int64_t raw_scene, std::int64_t raw_camera_id) {
    const auto scene = checked_id(raw_scene);
    const auto camera_id = checked_id(raw_camera_id);
    Scene scene_or_fail = scene_or_throw(scene);
    check(scene_or_fail.destroy_camera(camera_or_throw(camera_id, scene)), "destroy_camera");

    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.cameras.erase(camera_id);
}

JsonText do_camera_info(std::int64_t raw_scene, std::int64_t raw_camera) {
    const auto scene = checked_id(raw_scene);
    const auto camera = checked_id(raw_camera);
    const Camera camera_value = camera_or_throw(camera, scene);
    return json_result(Json{{"pose", to_json(camera_value.pose())},
                            {"view", to_json(camera_value.view())},
                            {"projection", to_json(camera_value.projection())}});
}

void do_camera_set_pose(std::int64_t raw_scene, std::int64_t raw_camera, const JsonText& payload) {
    const auto scene = checked_id(raw_scene);
    const auto camera = checked_id(raw_camera);
    const auto pose = decode_json<Pose>(Json::parse(payload.text));
    check(camera_or_throw(camera, scene).set_pose(pose), "set_pose");
}

void do_camera_set_view(std::int64_t raw_scene, std::int64_t raw_camera, const JsonText& payload) {
    const auto scene = checked_id(raw_scene);
    const auto camera = checked_id(raw_camera);
    const auto view = decode_json<View>(Json::parse(payload.text));
    check(camera_or_throw(camera, scene).set_view(view), "set_view");
}

void do_camera_set_projection(std::int64_t raw_scene, std::int64_t raw_camera, const JsonText& payload) {
    const auto scene = checked_id(raw_scene);
    const auto camera = checked_id(raw_camera);
    const auto projection = decode_json<Projection>(Json::parse(payload.text));
    check(camera_or_throw(camera, scene).set_projection(projection), "set_projection");
}

JsonText do_camera_vision(std::int64_t raw_scene, std::int64_t raw_camera) {
    const auto scene = checked_id(raw_scene);
    const auto camera = checked_id(raw_camera);
    const VisionSettings settings = camera_or_throw(camera, scene).vision();
    return json_result(Json{
        {"render_mode", settings.render_mode},
        {"denoiser", settings.denoiser},
        {"denoise", settings.denoise},
    });
}

void do_camera_set_vision(std::int64_t raw_scene, std::int64_t raw_camera, const JsonText& payload) {
    const auto scene = checked_id(raw_scene);
    const auto camera = checked_id(raw_camera);
    const auto desc = Json::parse(payload.text);
    if (!desc.is_object()) fail("vision settings must be an object");
    Camera camera_value = camera_or_throw(camera, scene);
    VisionSettings settings = camera_value.vision();
    if (const auto it = desc.find("render_mode"); it != desc.end()) {
        settings.render_mode = it->get<std::string>();
    }
    if (const auto it = desc.find("denoiser"); it != desc.end()) {
        settings.denoiser = it->get<std::string>();
    }
    if (const auto it = desc.find("denoise"); it != desc.end()) {
        settings.denoise = it->get<bool>();
    }
    const auto overrides = [&](const char* key) {
        const auto it = desc.find(key);
        return it == desc.end() ? std::string{} : it->dump();
    };
    check(camera_value.set_vision(settings, overrides("restir_settings"), overrides("reblur_settings")),
          "set_vision");
}

void do_camera_set_active(std::int64_t raw_scene, std::int64_t raw_camera) {
    const auto scene = checked_id(raw_scene);
    const auto camera = checked_id(raw_camera);
    Scene scene_value = scene_or_throw(scene);
    check(scene_value.set_active_camera(camera_or_throw(camera, scene)), "set_active_camera");
}

std::int64_t do_model_import(std::int64_t raw_scene_id, const std::string& path, const JsonText& payload) {
    const auto scene_id = checked_id(raw_scene_id);
    const auto desc = decode_json<GeometryDesc>(Json::parse(payload.text));
    Scene scene = scene_or_throw(scene_id);
    const ModelId model = unwrap(scene.import_model(path, desc), "import_model");

    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const std::uint32_t id = state.allocate();
    state.models.emplace(id, ModelEntry{scene_id, model});
    return static_cast<std::int64_t>(id);
}

JsonText do_model_state(std::int64_t raw_scene, std::int64_t raw_model) {
    const auto scene = checked_id(raw_scene);
    const auto model = checked_id(raw_model);
    Scene scene_value = scene_or_throw(scene);
    return json_result(to_json(scene_value.model_state(model_or_throw(model))));
}

void do_model_release(std::int64_t raw_scene, std::int64_t raw_model_id) {
    const auto scene = checked_id(raw_scene);
    const auto model_id = checked_id(raw_model_id);
    Scene scene_value = scene_or_throw(scene);
    check(scene_value.release_model(model_or_throw(model_id)), "release_model");

    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.models.erase(model_id);
}

template<class Entry>
std::weak_ptr<Entry> reference(const std::unordered_map<uint32_t, std::shared_ptr<Entry>>& entries, uint32_t id) {
    std::lock_guard lock(tables().mutex);
    return entries.at(id);
}

std::weak_ptr<SceneEntry> get_scene(int64_t id) {
    auto key = checked_id(id);
    scene_or_throw(key);
    return reference(tables().scenes, key);
}

std::weak_ptr<SceneEntry> create_scene(const std::string& name) {
    return get_scene(do_scene_create(name));
}

void SceneEntry::rename(const std::string& name) { do_scene_set_name(id, name); }
void SceneEntry::set_enabled(bool value) { do_scene_set_enabled(id, value); }
void SceneEntry::set_simulation(bool value) { do_scene_set_simulation_enabled(id, value); }
void SceneEntry::destroy() { do_scene_destroy(id); }

std::weak_ptr<ActorEntry> SceneEntry::create_actor(const std::string& name, const std::string& guid) {
    ActorDesc desc{};
    corona_actor_desc_default(&desc);
    desc.name = name;
    desc.guid = guid;
    return reference(tables().actors, create_actor_entry(id, std::move(desc)));
}

std::weak_ptr<ActorEntry> SceneEntry::actor_by_guid(const std::string& guid) const {
    auto actor = scene.actor_by_guid(guid);
    if (!actor) fail("unknown actor guid " + guid);
    return reference(tables().actors, actor_id_for(id, actor));
}

std::weak_ptr<CameraEntry> SceneEntry::create_camera() {
    CameraDesc desc{};
    corona_camera_desc_default(&desc);
    return reference(tables().cameras, create_camera_entry(id, desc));
}

void ActorEntry::rename(const std::string& name) { do_actor_set_name(scene, id, name); }
void ActorEntry::show(bool value) { do_actor_set_visible(scene, id, value); }
void ActorEntry::destroy() { do_actor_destroy(scene, id); }
void ActorEntry::move(Vec3 p) {
    auto transform = actor.transform();
    transform.position = p.native();
    check(actor.set_transform(transform), "set_transform");
}

void CameraEntry::set_fov(double value) {
    if (!(value > 0 && value < 180)) fail("fov must be between 0 and 180 degrees");
    auto pose = camera.pose();
    pose.fov = static_cast<float>(value);
    check(camera.set_pose(pose), "set_pose");
}

void CameraEntry::move(Vec3 p) {
    auto pose = camera.pose();
    pose.position = p.native();
    check(camera.set_pose(pose), "set_pose");
}

void CameraEntry::activate() { do_camera_set_active(scene, id); }
void CameraEntry::destroy() { do_camera_destroy(scene, id); }

bool scene_alive(uint32_t id) {
    auto& state = tables();
    std::lock_guard lock(state.mutex);
    const auto it = state.scenes.find(id);
    return it != state.scenes.end() && it->second->scene;
}

void register_scene_objects(Reflection::Registration& batch) {
    batch.value_type<Vec3>("Vec3").expose_to_scripts().expose_to_editor()
        .field("x", &Vec3::x).expose_to_scripts().expose_to_editor()
        .field("y", &Vec3::y).expose_to_scripts().expose_to_editor()
        .field("z", &Vec3::z).expose_to_scripts().expose_to_editor();
    batch.function("vec3", +[](double x, double y, double z) { return Vec3{x, y, z}; })
        .param("x", 0.).param("y", 0.).param("z", 0.).expose_to_scripts();

    batch.object_type<ActorEntry>("Actor", [](const ActorEntry& item) {
        return scene_alive(item.scene) && item.actor;
    }).expose_to_scripts().expose_to_editor()
        .property("id", &ActorEntry::identity).expose_to_scripts()
        .property("guid", &ActorEntry::guid).expose_to_scripts().expose_to_editor()
        .property("name", &ActorEntry::name, &ActorEntry::rename).expose_to_scripts().expose_to_editor()
        .property("visible", &ActorEntry::visible, &ActorEntry::show).expose_to_scripts().expose_to_editor()
        .property("position", &ActorEntry::position, &ActorEntry::move).expose_to_scripts().expose_to_editor()
        .method("destroy", &ActorEntry::destroy).expose_to_scripts();

    batch.object_type<CameraEntry>("Camera", [](const CameraEntry& item) {
        return scene_alive(item.scene) && item.camera;
    }).expose_to_scripts().expose_to_editor()
        .property("id", &CameraEntry::identity).expose_to_scripts()
        .property("position", &CameraEntry::position, &CameraEntry::move).expose_to_scripts().expose_to_editor()
        .property("fov", &CameraEntry::fov, &CameraEntry::set_fov).meta("unit", "degrees").expose_to_scripts().expose_to_editor()
        .method("activate", &CameraEntry::activate).expose_to_scripts()
        .method("destroy", &CameraEntry::destroy).expose_to_scripts();

    batch.object_type<SceneEntry>("Scene", [](const SceneEntry& item) {
        return static_cast<bool>(item.scene);
    }).expose_to_scripts().expose_to_editor()
        .property("id", &SceneEntry::identity).expose_to_scripts()
        .property("name", &SceneEntry::name, &SceneEntry::rename).expose_to_scripts().expose_to_editor()
        .property("enabled", &SceneEntry::enabled, &SceneEntry::set_enabled).expose_to_scripts().expose_to_editor()
        .property("simulation_enabled", &SceneEntry::simulation, &SceneEntry::set_simulation).expose_to_scripts().expose_to_editor()
        .property("actor_count", &SceneEntry::actor_count).expose_to_scripts().expose_to_editor()
        .property("camera_count", &SceneEntry::camera_count).expose_to_scripts().expose_to_editor()
        .method("create_actor", &SceneEntry::create_actor).param("name", "").param("guid", "").expose_to_scripts()
        .method("actor_by_guid", &SceneEntry::actor_by_guid).param("guid").expose_to_scripts()
        .method("create_camera", &SceneEntry::create_camera).expose_to_scripts()
        .method("destroy", &SceneEntry::destroy).expose_to_scripts();
    batch.function("engine.create_scene", &create_scene).param("name", "").expose_to_scripts();
    batch.function("scene.get", &get_scene).param("scene").expose_to_scripts();
}

}  // namespace

bool register_scene_bridge() { return register_scene_bridge(Reflection::runtime_registry()); }

bool register_scene_bridge(Reflection::Registry& registry) {
    if (g_owner.ok()) {
        return false;
    }
    Reflection::Registration batch;
    register_scene_objects(batch);
    // ---- engine ---------------------------------------------------------------
    batch.function("engine.info", &do_engine_info).expose_to_scripts();
    batch.function("engine.exit", &do_engine_exit).expose_to_scripts();
    batch.function("engine.flush", &do_engine_flush).expose_to_scripts();
    batch.function("texture.import", &do_texture_import).param("path").expose_to_scripts();

    // ---- scene ----------------------------------------------------------------
    batch.function("scene.list", &do_scene_list).expose_to_scripts();
    batch.function("scene.create", &do_scene_create).param("name", std::string{}).expose_to_scripts();
    batch.function("scene.destroy", &do_scene_destroy).param("scene").expose_to_scripts();
    batch.function("scene.info", &do_scene_info).param("scene").expose_to_scripts();
    batch.function("scene.create_trigger", &do_scene_create_trigger)
        .param("scene")
        .param("actor")
        .param("radius")
        .param("name")
        .expose_to_scripts();
    batch.function("scene.destroy_trigger", &do_scene_destroy_trigger)
        .param("scene")
        .param("id")
        .expose_to_scripts();
    batch.function("scene.poll_triggers", &do_scene_poll_triggers)
        .param("scene")
        .param("observer")
        .expose_to_scripts();
    batch.function("scene.set_name", &do_scene_set_name)
        .param("scene")
        .param("name")
        .expose_to_scripts();
    batch.function("scene.set_enabled", &do_scene_set_enabled)
        .param("scene")
        .param("enabled")
        .expose_to_scripts();
    batch.function("scene.set_simulation_enabled", &do_scene_set_simulation_enabled)
        .param("scene")
        .param("enabled")
        .expose_to_scripts();
    batch.function("scene.assets", &do_scene_assets).param("scene").expose_to_scripts();
    batch.function("scene.set_environment", &do_scene_set_environment)
        .param("scene")
        .param("environment")
        .expose_to_scripts();
    batch.function("scene.environment", &do_scene_environment).param("scene").expose_to_scripts();
    batch.function("scene.play_sound", &do_scene_play_sound)
        .param("scene")
        .param("desc")
        .expose_to_scripts();
    batch.function("scene.stop_sound", &do_scene_stop_sound)
        .param("scene")
        .param("sound")
        .expose_to_scripts();
    batch.function("scene.sound_count", &do_scene_sound_count).param("scene").expose_to_scripts();
    batch.function("scene.request_screenshot", &do_scene_request_screenshot)
        .param("scene")
        .param("desc")
        .expose_to_scripts();
    batch.function("scene.screenshot_state", &do_scene_screenshot_state)
        .param("scene")
        .param("screenshot")
        .expose_to_scripts();

    // ---- actor ----------------------------------------------------------------
    batch.function("scene.poll_actor_events", &do_scene_poll_actor_events)
        .param("scene")
        .expose_to_scripts();
    batch.function("actor.list", &do_actor_list).param("scene").expose_to_scripts();
    batch.function("actor.create", &do_actor_create).param("scene").param("desc").expose_to_scripts();
    batch.function("actor.destroy", &do_actor_destroy).param("scene").param("actor").expose_to_scripts();
    batch.function("actor.info", &do_actor_info).param("scene").param("actor").expose_to_scripts();
    batch.function("actor.set_transform", &do_actor_set_transform)
        .param("scene")
        .param("actor")
        .param("transform")
        .expose_to_scripts();
    batch.function("actor.set_matrix", &do_actor_set_matrix)
        .param("scene")
        .param("actor")
        .param("matrix")
        .expose_to_scripts();
    batch.function("actor.transform", &do_actor_transform)
        .param("scene")
        .param("actor")
        .expose_to_scripts();
    batch.function("actor.set_visible", &do_actor_set_visible)
        .param("scene")
        .param("actor")
        .param("visible")
        .expose_to_scripts();
    batch.function("actor.set_name", &do_actor_set_name)
        .param("scene")
        .param("actor")
        .param("name")
        .expose_to_scripts();
    batch.function("actor.set_materials", &do_actor_set_materials)
        .param("scene")
        .param("actor")
        .param("materials")
        .expose_to_scripts();
    batch.function("actor.bounds", &do_actor_bounds).param("scene").param("actor").expose_to_scripts();
    batch.function("actor.asset_state", &do_actor_asset_state)
        .param("scene")
        .param("actor")
        .expose_to_scripts();
    batch.function("actor.animation_state", &do_actor_animation_state)
        .param("scene")
        .param("actor")
        .expose_to_scripts();
    batch.function("actor.mechanics", &do_actor_mechanics)
        .param("scene")
        .param("actor")
        .expose_to_scripts();
    batch.function("actor.set_mechanics", &do_actor_set_mechanics)
        .param("scene")
        .param("actor")
        .param("state")
        .expose_to_scripts();
    batch.function("actor.move", &do_actor_move)
        .param("scene")
        .param("actor")
        .param("input")
        .expose_to_scripts();
    batch.function("actor.move_state", &do_actor_move_state)
        .param("scene")
        .param("actor")
        .expose_to_scripts();
    batch.function("actor.set_foot_plant", &do_actor_set_foot_plant)
        .param("scene")
        .param("actor")
        .param("bone")
        .param("chain_length", std::int64_t{3})
        .param("damping", 0.88)
        .param("weight_decay", 0.8)
        .expose_to_scripts();
    batch.function("actor.clear_foot_plant", &do_actor_clear_foot_plant)
        .param("scene")
        .param("actor")
        .param("bone")
        .expose_to_scripts();
    batch.function("actor.play_animation", &do_actor_play_animation)
        .param("scene")
        .param("actor")
        .param("clip")
        .param("blend_seconds", 0.2)
        .expose_to_scripts();
    batch.function("actor.pause_animation", &do_actor_pause_animation)
        .param("scene")
        .param("actor")
        .param("paused")
        .expose_to_scripts();
    batch.function("actor.stop_animation", &do_actor_stop_animation)
        .param("scene")
        .param("actor")
        .expose_to_scripts();
    batch.function("actor.set_animation_speed", &do_actor_set_animation_speed)
        .param("scene")
        .param("actor")
        .param("speed")
        .expose_to_scripts();
    batch.function("actor.set_animation_loop", &do_actor_set_animation_loop)
        .param("scene")
        .param("actor")
        .param("loop")
        .expose_to_scripts();

    // ---- camera ---------------------------------------------------------------
    batch.function("camera.list", &do_camera_list).param("scene").expose_to_scripts();
    batch.function("camera.create", &do_camera_create)
        .param("scene")
        .param("desc", JsonText{"{}"})
        .expose_to_scripts();
    batch.function("camera.destroy", &do_camera_destroy)
        .param("scene")
        .param("camera")
        .expose_to_scripts();
    batch.function("camera.info", &do_camera_info).param("scene").param("camera").expose_to_scripts();
    batch.function("camera.set_pose", &do_camera_set_pose)
        .param("scene")
        .param("camera")
        .param("pose")
        .expose_to_scripts();
    batch.function("camera.set_view", &do_camera_set_view)
        .param("scene")
        .param("camera")
        .param("view")
        .expose_to_scripts();
    batch.function("camera.set_projection", &do_camera_set_projection)
        .param("scene")
        .param("camera")
        .param("projection")
        .expose_to_scripts();
    batch.function("camera.vision", &do_camera_vision)
        .param("scene")
        .param("camera")
        .expose_to_scripts();
    batch.function("camera.set_vision", &do_camera_set_vision)
        .param("scene")
        .param("camera")
        .param("settings")
        .expose_to_scripts();
    batch.function("camera.set_active", &do_camera_set_active)
        .param("scene")
        .param("camera")
        .expose_to_scripts();

    // ---- model ----------------------------------------------------------------
    batch.function("model.import", &do_model_import)
        .param("scene")
        .param("path")
        .param("desc", JsonText{"{}"})
        .expose_to_scripts();
    batch.function("model.state", &do_model_state).param("scene").param("model").expose_to_scripts();
    batch.function("model.release", &do_model_release).param("scene").param("model").expose_to_scripts();

    g_owner = registry.commit(std::move(batch));
    return g_owner.ok();
}

void unregister_scene_bridge() { g_owner.reset(); }

}  // namespace Corona::Sdk::Bridge
