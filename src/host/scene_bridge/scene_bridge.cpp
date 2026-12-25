#include "scene_bridge.h"

#include <CoronaEngine.h>

#include <resource/resource_manager.h>

#include <horizon/core/logging.h>

#include <atomic>
#include <services/reflection/reflection.h>

#include <algorithm>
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
struct ActorEventState {
    bool asset_ready{false};
    bool animation_finished{false};
};

float component(const double& v) {
    if (!std::isfinite(v) || std::abs(v) > (std::numeric_limits<float>::max)())
        throw std::invalid_argument("component outside float range");
    return static_cast<float>(v);
}

}  // namespace

// Field name deduction requires types with external linkage on MSVC.
struct Vec3 {
    double x, y, z;
    ktm::fvec3 native() const { return {component(x), component(y), component(z)}; }
};

struct Rotation {
    double pitch{}, yaw{}, roll{};
    EulerRadians native() const { return {component(pitch), component(yaw), component(roll)}; }
};

struct EngineState {
    std::string version;
    bool initialized, should_exit;
};

struct ActorEvent {
    std::string target, kind;
    std::optional<std::string> clip;
};

struct Color {
    double r, g, b, a;
};

namespace {
Vec3 vector_from(const ktm::fvec3& v) { return {v.x, v.y, v.z}; }
struct ModelEntry;

// The bridge table owns each object. All languages refer to the same entry,
// and erasing an entry expires every outstanding reflected weak reference.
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
    Transform transform() const { return actor.transform(); }
    void set_transform(const Transform&);
    void set_matrix(const std::vector<double>&);
    void play_animation(const std::string&, double);
    void pause_animation(bool);
    void stop_animation();
    void set_animation_speed(double);
    void set_animation_loop(bool);
    Rotation rotation() const {
        const auto r = actor.transform().rotation;
        return {r.pitch, r.yaw, r.roll};
    }
    std::string model_path() const { return actor.model_path(); }
    Aabb bounds() const { return actor.bounds(); }
    AssetState asset_state() const { return actor.asset_state(); }
    AnimationState animation() const { return actor.animation_state(); }
    MechanicsState mechanics() const { return actor.mechanics(); }
    void set_mechanics(const MechanicsState&);
    bool has_body() const { return actor.has_body(); }
    void submit_move(const MoveInput&);
    MoveState move_state() const { return actor.move_state(); }
    void set_rotation(Rotation);
    uint32_t material_count() const { return actor.material_count(); }
    std::vector<MaterialOverride> materials() const { return actor.material_overrides(); }
    MaterialOverride material(uint32_t index) const;
    void set_material(const MaterialOverride&);
    void set_materials(const std::vector<MaterialOverride>&);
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
    Pose pose() const { return camera.pose(); }
    View view() const { return camera.view(); }
    Projection projection() const { return camera.projection(); }
    VisionSettings vision() const { return camera.vision(); }
    bool active() const;
    void set_pose(const Pose&);
    void set_view(const View&);
    void set_projection(const Projection&);
    void set_vision(const VisionSettings&);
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
    Aabb bounds() const { return scene.bounds(); }
    AssetSummary assets() const { return scene.assets(); }
    EnvironmentState environment() const { return scene.environment(); }
    bool has_authored_lighting() const { return scene.has_authored_lighting(); }
    void set_environment(const EnvironmentState&);
    uint64_t request_screenshot(const std::string& path, uint32_t camera, uint32_t render_frames,
                                uint32_t warmup_frames, const std::string& timings_path);
    ScreenshotState screenshot_state(uint64_t) const;
    std::optional<std::weak_ptr<CameraEntry>> camera_by_id(uint32_t camera) const;
    TriggerId create_trigger(uint32_t target, double radius, const std::string& name);
    void destroy_trigger(TriggerId trigger);
    uint64_t play_sound(SoundDesc sound, uint32_t source);
    std::vector<TriggerEvent> poll_triggers(uint32_t);
    std::vector<ActorEvent> poll_actor_events() const;
    std::vector<std::weak_ptr<ModelEntry>> models() const;
    std::optional<std::weak_ptr<ModelEntry>> find_model(uint32_t) const;
    std::weak_ptr<ModelEntry> import_model(const std::string&, double, uint32_t);
    void rename(const std::string&);
    void set_enabled(bool);
    void set_simulation(bool);
    std::weak_ptr<ActorEntry> create_actor(const std::string&, const std::string&, ActorDesc);
    std::optional<std::weak_ptr<ActorEntry>> actor_by_id(std::int64_t) const;
    std::optional<std::weak_ptr<ActorEntry>> actor_by_guid(const std::string&) const;
    std::weak_ptr<CameraEntry> create_camera(const CameraDesc&);
    std::vector<std::weak_ptr<ActorEntry>> actors() const;
    std::vector<std::weak_ptr<CameraEntry>> cameras() const;
    std::optional<std::weak_ptr<CameraEntry>> active_camera() const;
    void destroy();
};

struct ModelEntry {
    uint32_t scene, id;
    ModelId model;

    uint32_t identity() const { return id; }
    AssetState state() const;
    void release();
};

struct Tables {
    std::mutex mutex;
    std::uint32_t next_id = 1;
    std::unordered_map<std::uint32_t, std::shared_ptr<SceneEntry>> scenes;
    std::unordered_map<std::uint32_t, std::shared_ptr<ActorEntry>> actors;
    std::unordered_map<std::uint32_t, std::shared_ptr<CameraEntry>> cameras;
    std::unordered_map<std::uint32_t, std::shared_ptr<ModelEntry>> models;

    std::uint32_t allocate() { return next_id++; }
};

Tables& tables() {
    static Tables instance;
    return instance;
}

Reflection::RegistrationResult g_owner;

// A revision coalesces bursts of structural edits without retaining per-page queues.
std::atomic<std::uint64_t> scene_revision{0};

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

std::shared_ptr<SceneEntry> scene_entry(std::uint32_t id) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.scenes.find(id);
    if (found == state.scenes.end() || !found->second->scene) {
        fail("unknown scene " + std::to_string(id));
    }
    return found->second;
}

Scene scene_or_throw(std::uint32_t id) { return scene_entry(id)->scene; }

// 外部（宿主直接调 SDK）创建的 actor 也需要 id：按 ActorId 做惰性登记。
// 前端拿到的 model id 是桥接表里的小整数；SDK 要的是引擎的 64 位 ModelId。
std::shared_ptr<ModelEntry> lookup_model(uint32_t scene, uint32_t id) {
    auto& state = tables();
    std::lock_guard lock(state.mutex);
    auto it = state.models.find(id);
    return it != state.models.end() && it->second->scene == scene ? it->second : nullptr;
}

std::shared_ptr<ModelEntry> model_or_throw(uint32_t scene, uint32_t id) {
    auto entry = lookup_model(scene, id);
    if (!entry) fail("unknown model " + std::to_string(id) + " in scene " + std::to_string(scene));
    return entry;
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
    // A create may have waited for the DAG while do_scene_destroy retired
    // this scene. Never put a late handle back into the bridge's tables.
    if (!state.scenes.contains(scene_id) || !camera)
        fail("camera or scene expired during creation");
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

std::shared_ptr<ActorEntry> find_actor_entry(std::uint32_t id, std::uint32_t scene) {
    auto& state = tables();
    std::lock_guard lock(state.mutex);
    const auto it = state.actors.find(id);
    if (it == state.actors.end() || it->second->scene != scene || !it->second->actor) return {};
    return it->second;
}

std::shared_ptr<ActorEntry> actor_entry_or_throw(std::uint32_t id, std::uint32_t scene) {
    auto actor = find_actor_entry(id, scene);
    if (!actor) fail("unknown actor " + std::to_string(id));
    return actor;
}

Actor actor_or_throw(std::uint32_t id, std::uint32_t scene) {
    return actor_entry_or_throw(id, scene)->actor;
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

Json actor_json(std::uint32_t actor_id, const Actor& actor) {
    const Json info{{"id", actor_id},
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

EngineState engine_state() {
    auto& engine = Engine::instance();
    return {"0.5.0", static_cast<bool>(engine), engine.should_exit()};
}

Json do_engine_info() {
    const auto state = engine_state();
    return Json{{"version", state.version}, {"initialized", state.initialized}, {"should_exit", state.should_exit}};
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

template<class Entry>
std::weak_ptr<Entry> reference(const std::unordered_map<uint32_t, std::shared_ptr<Entry>>& entries, uint32_t id) {
    std::lock_guard lock(tables().mutex);
    return entries.at(id);
}

std::weak_ptr<SceneEntry> get_scene(int64_t id) { return scene_entry(checked_id(id)); }

std::vector<std::weak_ptr<SceneEntry>> scenes() {
    std::vector<std::weak_ptr<SceneEntry>> result;
    auto& state = tables();
    std::lock_guard lock(state.mutex);
    result.reserve(state.scenes.size());
    for (const auto& [id, entry] : state.scenes)
        if (entry->scene) result.emplace_back(entry);
    return result;
}

std::vector<std::weak_ptr<ActorEntry>> SceneEntry::actors() const {
    std::vector<std::weak_ptr<ActorEntry>> result;
    for (const auto& actor : scene.actors())
        if (actor) result.push_back(reference(tables().actors, actor_id_for(id, actor)));
    return result;
}

std::vector<std::weak_ptr<CameraEntry>> SceneEntry::cameras() const {
    std::vector<std::weak_ptr<CameraEntry>> result;
    for (const auto& camera : scene.cameras())
        if (camera) result.push_back(reference(tables().cameras, camera_id_for(id, camera)));
    return result;
}

std::optional<std::weak_ptr<CameraEntry>> SceneEntry::active_camera() const {
    auto camera = scene.active_camera();
    if (!camera) return std::nullopt;
    return reference(tables().cameras, camera_id_for(id, camera));
}

Json do_scene_list() {
    Json list = Json::array();
    for (const auto& ref : scenes())
        if (auto entry = ref.lock())
            list.push_back(Json{{"id", entry->id}, {"name", entry->name()},
                                {"enabled", entry->enabled()}, {"simulation", entry->simulation()}});
    return list;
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
    ++scene_revision;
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
            it = it->second->scene == id ? state.models.erase(it) : std::next(it);
        }
        state.scenes.erase(found);
    }
    check(Engine::instance().destroy_scene(scene), "destroy_scene");
    ++scene_revision;
}

TriggerId SceneEntry::create_trigger(uint32_t target, double radius, const std::string& name) {
    return unwrap(scene.create_trigger(actor_or_throw(target, id), component(radius), name), "create_trigger");
}

void SceneEntry::destroy_trigger(TriggerId trigger) {
    check(scene.destroy_trigger(trigger), "destroy_trigger");
}

std::int64_t do_scene_create_trigger(std::int64_t raw_scene_id, std::int64_t raw_actor, double radius,
                                     const std::string& name) {
    const auto id = checked_id(raw_scene_id);
    return SceneEntry{id, scene_or_throw(id)}.create_trigger(checked_id(raw_actor), radius, name);
}

void do_scene_destroy_trigger(std::int64_t raw_scene_id, std::int64_t id) {
    const auto scene = checked_id(raw_scene_id);
    SceneEntry{scene, scene_or_throw(scene)}.destroy_trigger(static_cast<TriggerId>(id));
}

std::vector<TriggerEvent> SceneEntry::poll_triggers(uint32_t observer) {
    return scene.poll_triggers(actor_or_throw(observer, id));
}

Json do_scene_poll_triggers(std::int64_t raw_scene_id, std::int64_t raw_observer) {
    Json list = Json::array();
    for (const auto& event : scene_entry(checked_id(raw_scene_id))->poll_triggers(checked_id(raw_observer))) {
        list.push_back(Json{{"id", event.id},
                            {"name", event.name},
                            {"target", event.target},
                            {"entered", event.entered}});
    }
    return list;
}

Json do_scene_info(std::int64_t raw_id) {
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
    return info;
}

void do_scene_set_name(std::int64_t raw_scene, const std::string& name) {
    const auto scene = checked_id(raw_scene);
    check(scene_or_throw(scene).set_name(name), "set_name");
    ++scene_revision;
}

void do_scene_set_enabled(std::int64_t raw_scene, bool enabled) {
    const auto scene = checked_id(raw_scene);
    check(scene_or_throw(scene).set_enabled(enabled), "set_enabled");
    ++scene_revision;
}

void do_scene_set_simulation_enabled(std::int64_t raw_scene, bool enabled) {
    const auto scene = checked_id(raw_scene);
    check(scene_or_throw(scene).set_simulation_enabled(enabled), "set_simulation_enabled");
    ++scene_revision;
}

Json do_scene_assets(std::int64_t raw_scene) {
    const auto scene = checked_id(raw_scene);
    return to_json(scene_or_throw(scene).assets());
}

void do_scene_set_environment(std::int64_t raw_scene, const Json& payload) {
    const auto scene = checked_id(raw_scene);
    const auto& desc = payload;
    if (!desc.is_object()) fail("environment must be an object");
    const auto lighting = desc.find("authored_lighting");
    const auto text = lighting == desc.end() ? std::string{} : lighting->dump();
    check(scene_or_throw(scene).set_environment(environment_from(desc), text), "set_environment");
}

Json do_scene_environment(std::int64_t raw_scene) {
    const auto scene = checked_id(raw_scene);
    return to_json(scene_or_throw(scene).environment());
}

uint64_t SceneEntry::play_sound(SoundDesc sound, uint32_t source) {
    if (sound.path.empty()) fail("sound.path is required");
    if (source) sound.source = actor_or_throw(source, id).id();
    return unwrap(scene.play_sound(sound), "play_sound").bits;
}

std::int64_t do_scene_play_sound(std::int64_t raw_scene_id, const Json& payload) {
    const auto id = checked_id(raw_scene_id);
    if (!payload.is_object()) fail("sound desc must be an object");
    auto sound = make_desc<SoundDesc>();
    sound.path = payload.value("path", sound.path);
    sound.volume = payload.value("volume", sound.volume);
    sound.loop = payload.value("loop", sound.loop);
    const auto source = payload.find("source");
    const auto actor = source == payload.end() || source->is_null() ? 0 : source->get<std::int64_t>();
    return SceneEntry{id, scene_or_throw(id)}.play_sound(sound, actor ? checked_id(actor) : 0);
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

uint64_t SceneEntry::request_screenshot(const std::string& path, uint32_t camera, uint32_t render_frames,
                                        uint32_t warmup_frames, const std::string& timings_path) {
    ScreenshotDesc shot{};
    corona_screenshot_desc_default(&shot);
    shot.path = path;
    if (camera) shot.camera = camera_or_throw(camera, id).id();
    shot.render_frames = render_frames;
    shot.warmup_frames = warmup_frames;
    shot.timings_path = timings_path;
    return unwrap(scene.request_screenshot(shot), "request_screenshot").bits;
}

std::int64_t do_scene_request_screenshot(std::int64_t raw_scene_id, const Json& desc) {
    if (!desc.is_object()) fail("screenshot desc must be an object");
    const auto camera = desc.contains("camera") && !desc.at("camera").is_null() && desc.at("camera") != 0
                            ? checked_id(desc.at("camera").get<int64_t>()) : 0u;
    return static_cast<int64_t>(scene_entry(checked_id(raw_scene_id))->request_screenshot(
        desc.value("path", ""), camera, desc.value("render_frames", 0u),
        desc.value("warmup_frames", 0u), desc.value("timings_path", "")));
}

ScreenshotState SceneEntry::screenshot_state(uint64_t bits) const {
    auto state = scene.screenshot_state(ScreenshotId{bits});
    if (state.status == Status::StaleHandle) fail("screenshot id is stale");
    return state;
}

Json do_scene_screenshot_state(std::int64_t raw_scene_id, std::int64_t screenshot_bits) {
    const auto state = scene_entry(checked_id(raw_scene_id))->screenshot_state(screenshot_bits);
    return Json{
        {"done", state.done},
        {"ok", state.ok},
        {"status", Corona::Sdk::to_string(state.status)},
        {"path", state.path},
    };
}

std::vector<ActorEvent> SceneEntry::poll_actor_events() const {
    std::vector<ActorEvent> list;
    std::lock_guard<std::mutex> lock(tables().mutex);
    for (auto& [key, entry] : tables().actors) {
        if (entry->scene != id || !entry->actor) continue;
        const std::string guid = entry->actor.guid();
        if (guid.empty()) continue;
        const auto asset = entry->actor.asset_state();
        const auto animation = entry->actor.animation_state();
        auto& state = entry->events;
        const bool asset_ready = asset == Corona::Sdk::AssetState::Ready;
        if (asset_ready && !state.asset_ready) {
            list.push_back({guid, "asset_ready", std::nullopt});
        }
        state.asset_ready = asset_ready;
        if (!animation.current_clip.empty() && animation.finished && !state.animation_finished) {
            list.push_back({guid, "animation_end", animation.current_clip});
        }
        state.animation_finished = animation.finished;
    }
    return list;
}

Json do_scene_poll_actor_events(std::int64_t raw_scene) {
    Json list = Json::array();
    for (const auto& event : scene_entry(checked_id(raw_scene))->poll_actor_events()) {
        Json row{{"target", event.target}, {"kind", event.kind}};
        if (event.clip) row["clip"] = *event.clip;
        list.push_back(std::move(row));
    }
    return list;
}

Json do_actor_list(std::int64_t raw_scene_id) {
    Json list = Json::array();
    for (const auto& ref : scene_entry(checked_id(raw_scene_id))->actors())
        if (auto entry = ref.lock()) list.push_back(actor_json(entry->id, entry->actor));
    return list;
}

uint32_t create_actor_entry(uint32_t scene_id, ActorDesc desc) {
    Scene scene = scene_or_throw(scene_id);

    if (desc.geometry.has_value() && desc.geometry->model_id != 0) {
        // 句柄回译：前端拿到的是桥接表里的小整数，SDK 要引擎的 64 位 ModelId。
        desc.geometry->model_id =
            model_or_throw(scene_id, checked_id(desc.geometry->model_id))->model.bits;
    }
    Actor actor = unwrap(scene.create_actor(desc), "create_actor");
    const auto id = actor_id_for(scene_id, actor);
    ++scene_revision;
    return id;
}

std::int64_t do_actor_create(std::int64_t raw_scene_id, const Json& payload) {
    return create_actor_entry(checked_id(raw_scene_id), decode_json<ActorDesc>(payload));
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
    ++scene_revision;
}

Json do_actor_info(std::int64_t raw_scene_id, std::int64_t raw_actor_id) {
    const auto scene_id = checked_id(raw_scene_id);
    const auto actor_id = checked_id(raw_actor_id);
    const Actor actor = actor_or_throw(actor_id, scene_id);
    Json info = actor_json(actor_id, actor);
    info["bounds"] = to_json(actor.bounds());
    info["materials"] = Json::array();
    for (const MaterialOverride& material : actor.material_overrides()) {
        info["materials"].push_back(to_json(material));
    }
    return info;
}

void do_actor_set_transform(std::int64_t raw_scene, std::int64_t raw_actor, const Json& payload) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    const auto transform = decode_json<Transform>(payload);
    check(actor_or_throw(actor, scene).set_transform(transform), "set_transform");
}

void apply_matrix(Actor actor, const std::vector<double>& values) {
    if (values.size() != 16) fail("expected a 16-element column-major matrix");
    ktm::fmat4x4 matrix;
    for (int i = 0; i < 16; ++i) {
        matrix[i / 4][i % 4] = component(values[i]);
    }
    if (matrix[0][3] != 0.f || matrix[1][3] != 0.f || matrix[2][3] != 0.f || matrix[3][3] != 1.f) {
        fail("expected an affine matrix");
    }
    check(actor.set_matrix(matrix), "set_matrix");
}

void ActorEntry::set_matrix(const std::vector<double>& values) { apply_matrix(actor, values); }

void do_actor_set_matrix(std::int64_t raw_scene, std::int64_t raw_actor, const Json& payload) {
    if (!payload.is_array() || payload.size() != 16) fail("expected a 16-element column-major matrix");
    std::vector<double> values;
    for (const auto& item : payload) {
        if (!item.is_number()) fail("matrix entries must be finite numbers");
        values.push_back(item.get<double>());
    }
    apply_matrix(actor_or_throw(checked_id(raw_actor), checked_id(raw_scene)), values);
}

Json do_actor_transform(std::int64_t raw_scene, std::int64_t raw_actor) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    return to_json(actor_or_throw(actor, scene).transform());
}

void do_actor_set_visible(std::int64_t raw_scene, std::int64_t raw_actor, bool visible) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    check(actor_or_throw(actor, scene).set_visible(visible), "set_visible");
    ++scene_revision;
}

void do_actor_set_name(std::int64_t raw_scene, std::int64_t raw_actor, const std::string& name) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    check(actor_or_throw(actor, scene).set_name(name), "set_name");
    ++scene_revision;
}

void do_actor_set_materials(std::int64_t raw_scene, std::int64_t raw_actor, const Json& payload) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    const auto& materials = payload;
    if (!materials.is_array()) {
        fail("materials must be an array");
    }
    std::vector<MaterialOverride> overrides;
    overrides.reserve(materials.size());
    for (const Json& entry : materials) {
        overrides.push_back(material_from(entry));
    }
    actor_entry_or_throw(actor, scene)->set_materials(overrides);
}

Json do_actor_bounds(std::int64_t raw_scene, std::int64_t raw_actor) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    return to_json(actor_or_throw(actor, scene).bounds());
}

Json do_actor_asset_state(std::int64_t raw_scene, std::int64_t raw_actor) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    return to_json(actor_or_throw(actor, scene).asset_state());
}

Json do_actor_animation_state(std::int64_t raw_scene, std::int64_t raw_actor) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    return to_json(actor_or_throw(actor, scene).animation_state());
}

Json do_actor_mechanics(std::int64_t raw_scene, std::int64_t raw_actor) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    return to_json(actor_or_throw(actor, scene).mechanics());
}

void do_actor_set_mechanics(std::int64_t raw_scene, std::int64_t raw_actor, const Json& payload) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    const auto state = decode_json<MechanicsState>(payload);
    check(actor_or_throw(actor, scene).set_mechanics(state), "set_mechanics");
}

void ActorEntry::submit_move(const MoveInput& input) {
    check(actor.move(input), "move");
}

void do_actor_move(std::int64_t raw_scene, std::int64_t raw_actor, const Json& payload) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    const auto& input = payload;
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
    actor_entry_or_throw(actor, scene)->submit_move(move);
}

Json do_actor_move_state(std::int64_t raw_scene, std::int64_t raw_actor) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    const MoveState state = actor_or_throw(actor, scene).move_state();
    return Json{
        {"valid", state.valid},
        {"in_flight", state.in_flight},
        {"status", Corona::Sdk::to_string(state.status)},
        {"grounded", state.grounded},
        {"ceiling", state.ceiling},
        {"collided", state.collided},
        {"position", {state.position.x, state.position.y, state.position.z}},
        {"normal", {state.normal.x, state.normal.y, state.normal.z}},
        {"rotation", {state.rotation.x, state.rotation.y, state.rotation.z}},
    };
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

void ActorEntry::play_animation(const std::string& clip, double blend) {
    check(actor.play_animation(clip, component(blend)), "play_animation");
}
void ActorEntry::pause_animation(bool paused) { check(actor.pause_animation(paused), "pause_animation"); }
void ActorEntry::stop_animation() { check(actor.stop_animation(), "stop_animation"); }
void ActorEntry::set_animation_speed(double speed) {
    check(actor.set_animation_speed(component(speed)), "set_animation_speed");
}
void ActorEntry::set_animation_loop(bool loop) { check(actor.set_animation_loop(loop), "set_animation_loop"); }

void do_actor_play_animation(std::int64_t raw_scene, std::int64_t raw_actor, const std::string& clip,
                             double blend_seconds) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    actor_entry_or_throw(actor, scene)->play_animation(clip, blend_seconds);
}

void do_actor_pause_animation(std::int64_t raw_scene, std::int64_t raw_actor, bool paused) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    actor_entry_or_throw(actor, scene)->pause_animation(paused);
}

void do_actor_stop_animation(std::int64_t raw_scene, std::int64_t raw_actor) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    actor_entry_or_throw(actor, scene)->stop_animation();
}

void do_actor_set_animation_speed(std::int64_t raw_scene, std::int64_t raw_actor, double speed) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    actor_entry_or_throw(actor, scene)->set_animation_speed(speed);
}

void do_actor_set_animation_loop(std::int64_t raw_scene, std::int64_t raw_actor, bool loop) {
    const auto scene = checked_id(raw_scene);
    const auto actor = checked_id(raw_actor);
    actor_entry_or_throw(actor, scene)->set_animation_loop(loop);
}

Json camera_json(const Camera& camera) {
    return Json{{"pose", to_json(camera.pose())}, {"view", to_json(camera.view())},
                {"projection", to_json(camera.projection())}};
}

Json do_camera_list(std::int64_t raw_scene_id) {
    auto scene = scene_entry(checked_id(raw_scene_id));
    const auto active = scene->active_camera();
    Json list = Json::array();
    for (const auto& ref : scene->cameras()) {
        if (auto entry = ref.lock()) {
            auto row = camera_json(entry->camera);
            row["id"] = entry->id;
            row["active"] = active && active->lock() == entry;
            list.push_back(std::move(row));
        }
    }
    return list;
}

uint32_t create_camera_entry(uint32_t scene_id, const CameraDesc& desc) {
    Scene scene = scene_or_throw(scene_id);
    Camera camera = unwrap(scene.create_camera(desc), "create_camera");
    return camera_id_for(scene_id, camera);
}

std::int64_t do_camera_create(std::int64_t raw_scene_id, const Json& payload) {
    return create_camera_entry(checked_id(raw_scene_id), decode_json<CameraDesc>(payload));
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

Json do_camera_info(std::int64_t raw_scene, std::int64_t raw_camera) {
    const auto scene = checked_id(raw_scene);
    const auto camera = checked_id(raw_camera);
    return camera_json(camera_or_throw(camera, scene));
}

void do_camera_set_pose(std::int64_t raw_scene, std::int64_t raw_camera, const Json& payload) {
    const auto scene = checked_id(raw_scene);
    const auto camera = checked_id(raw_camera);
    const auto pose = decode_json<Pose>(payload);
    check(camera_or_throw(camera, scene).set_pose(pose), "set_pose");
}

void do_camera_set_view(std::int64_t raw_scene, std::int64_t raw_camera, const Json& payload) {
    const auto scene = checked_id(raw_scene);
    const auto camera = checked_id(raw_camera);
    const auto view = decode_json<View>(payload);
    check(camera_or_throw(camera, scene).set_view(view), "set_view");
}

void do_camera_set_projection(std::int64_t raw_scene, std::int64_t raw_camera, const Json& payload) {
    const auto scene = checked_id(raw_scene);
    const auto camera = checked_id(raw_camera);
    const auto projection = decode_json<Projection>(payload);
    check(camera_or_throw(camera, scene).set_projection(projection), "set_projection");
}

Json do_camera_vision(std::int64_t raw_scene, std::int64_t raw_camera) {
    const auto scene = checked_id(raw_scene);
    const auto camera = checked_id(raw_camera);
    const VisionSettings settings = camera_or_throw(camera, scene).vision();
    return Json{
        {"render_mode", settings.render_mode},
        {"denoiser", settings.denoiser},
        {"denoise", settings.denoise},
    };
}

void do_camera_set_vision(std::int64_t raw_scene, std::int64_t raw_camera, const Json& payload) {
    const auto scene = checked_id(raw_scene);
    const auto camera = checked_id(raw_camera);
    const auto& desc = payload;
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

std::shared_ptr<ModelEntry> import_entry(uint32_t scene, const std::string& path, const GeometryDesc& desc) {
    auto model = unwrap(scene_or_throw(scene).import_model(path, desc), "import_model");
    auto& state = tables();
    std::lock_guard lock(state.mutex);
    const auto id = state.allocate();
    auto entry = std::make_shared<ModelEntry>(scene, id, model);
    state.models.emplace(id, entry);
    return entry;
}

std::weak_ptr<ModelEntry> SceneEntry::import_model(const std::string& path, double scale, uint32_t flags) {
    GeometryDesc desc{};
    corona_geometry_desc_default(&desc);
    desc.scale = component(scale);
    desc.import_flags = flags;
    return import_entry(id, path, desc);
}

std::optional<std::weak_ptr<ModelEntry>> SceneEntry::find_model(uint32_t key) const {
    auto entry = lookup_model(id, key);
    if (!entry) return std::nullopt;
    return std::weak_ptr<ModelEntry>(entry);
}

std::vector<std::weak_ptr<ModelEntry>> SceneEntry::models() const {
    auto& state = tables();
    std::lock_guard lock(state.mutex);
    std::vector<std::weak_ptr<ModelEntry>> result;
    for (const auto& [key, entry] : state.models)
        if (entry->scene == id) result.emplace_back(entry);
    return result;
}

AssetState ModelEntry::state() const { return scene_or_throw(scene).model_state(model); }

void ModelEntry::release() {
    check(scene_or_throw(scene).release_model(model), "release_model");
    auto& state = tables();
    std::lock_guard lock(state.mutex);
    state.models.erase(id);
}

std::int64_t do_model_import(std::int64_t raw_scene, const std::string& path, const Json& payload) {
    return import_entry(checked_id(raw_scene), path, decode_json<GeometryDesc>(payload))->id;
}

Json do_model_state(std::int64_t raw_scene, std::int64_t raw_model) {
    return to_json(model_or_throw(checked_id(raw_scene), checked_id(raw_model))->state());
}

void do_model_release(std::int64_t raw_scene, std::int64_t raw_model) {
    model_or_throw(checked_id(raw_scene), checked_id(raw_model))->release();
}

std::weak_ptr<SceneEntry> create_scene(const std::string& name) {
    return get_scene(do_scene_create(name));
}

void SceneEntry::rename(const std::string& name) { do_scene_set_name(id, name); }
void SceneEntry::set_enabled(bool value) { do_scene_set_enabled(id, value); }
void SceneEntry::set_simulation(bool value) { do_scene_set_simulation_enabled(id, value); }
void SceneEntry::destroy() { do_scene_destroy(id); }

std::weak_ptr<ActorEntry> SceneEntry::create_actor(const std::string& name, const std::string& guid,
                                                    ActorDesc desc) {
    if (!name.empty()) desc.name = name;
    if (!guid.empty()) desc.guid = guid;
    return reference(tables().actors, create_actor_entry(id, std::move(desc)));
}

std::optional<std::weak_ptr<ActorEntry>> SceneEntry::actor_by_id(std::int64_t raw) const {
    auto actor = find_actor_entry(checked_id(raw), id);
    if (!actor) return std::nullopt;
    return std::weak_ptr<ActorEntry>{actor};
}

std::optional<std::weak_ptr<ActorEntry>> SceneEntry::actor_by_guid(const std::string& guid) const {
    auto actor = scene.actor_by_guid(guid);
    if (!actor) return std::nullopt;
    return reference(tables().actors, actor_id_for(id, actor));
}

std::optional<std::weak_ptr<CameraEntry>> SceneEntry::camera_by_id(uint32_t camera) const {
    auto& state = tables();
    std::lock_guard lock(state.mutex);
    const auto it = state.cameras.find(camera);
    if (it == state.cameras.end() || it->second->scene != id || !it->second->camera) return std::nullopt;
    return it->second;
}

std::weak_ptr<CameraEntry> SceneEntry::create_camera(const CameraDesc& desc) {
    return reference(tables().cameras, create_camera_entry(id, desc));
}

void ActorEntry::set_transform(const Transform& t) {
    check(actor.set_transform(t), "set_transform");
}

void ActorEntry::set_rotation(Rotation rotation) {
    auto t = actor.transform();
    t.rotation = rotation.native();
    check(actor.set_transform(t), "set_transform");
}

MaterialOverride ActorEntry::material(uint32_t index) const {
    auto rows = actor.material_overrides();
    if (index >= rows.size()) fail("material override index out of range");
    return rows[index];
}

void ActorEntry::set_material(const MaterialOverride& material) {
    auto rows = actor.material_overrides();
    const auto found = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
        if (material.index) return row.index == material.index;
        return !row.index && row.name == material.name;
    });
    if (found == rows.end()) rows.push_back(material);
    else *found = material;
    set_materials(rows);
}

void ActorEntry::set_materials(const std::vector<MaterialOverride>& rows) {
    check(actor.set_material_overrides(rows), "set_material_overrides");
}

void ActorEntry::rename(const std::string& name) { do_actor_set_name(scene, id, name); }
void ActorEntry::show(bool value) { do_actor_set_visible(scene, id, value); }
void ActorEntry::destroy() { do_actor_destroy(scene, id); }
void ActorEntry::move(Vec3 p) {
    auto transform = actor.transform();
    transform.position = p.native();
    check(actor.set_transform(transform), "set_transform");
}

void ActorEntry::set_mechanics(const MechanicsState& v) { check(actor.set_mechanics(v), "set_mechanics"); }
void SceneEntry::set_environment(const EnvironmentState& v) { check(scene.set_environment(v), "set_environment"); }
bool CameraEntry::active() const {
    const auto current = scene_or_throw(scene).active_camera();
    return current && current.id().bits == camera.id().bits;
}
void CameraEntry::set_pose(const Pose& value) {
    if (!(value.fov > 0 && value.fov < 180)) fail("fov must be between 0 and 180 degrees");
    check(camera.set_pose(value), "set_pose");
}
void CameraEntry::set_view(const View& value) { check(camera.set_view(value), "set_view"); }
void CameraEntry::set_projection(const Projection& value) { check(camera.set_projection(value), "set_projection"); }
void CameraEntry::set_vision(const VisionSettings& value) { check(camera.set_vision(value), "set_vision"); }

void CameraEntry::set_fov(double value) {
    auto pose = camera.pose();
    pose.fov = component(value);
    set_pose(pose);
}

void CameraEntry::move(Vec3 p) {
    auto pose = camera.pose();
    pose.position = p.native();
    set_pose(pose);
}

void CameraEntry::activate() { do_camera_set_active(scene, id); }
void CameraEntry::destroy() { do_camera_destroy(scene, id); }

bool scene_alive(uint32_t id) {
    auto& state = tables();
    std::lock_guard lock(state.mutex);
    const auto it = state.scenes.find(id);
    return it != state.scenes.end() && it->second->scene;
}

// Apply conversions by storage type. No per-structure field lists are needed.
struct SdkReflection : SdkFields {
    using AggregateFields::read;
    using AggregateFields::write;

    static double read(float v) { return v; }
    static void write(float& dest, double v) { dest = component(v); }
    static Vec3 read(const ktm::fvec3& v) { return vector_from(v); }
    static void write(ktm::fvec3& dest, const Vec3& v) { dest = v.native(); }
    static Rotation read(const EulerRadians& r) { return {r.pitch, r.yaw, r.roll}; }
    static void write(EulerRadians& dest, const Rotation& r) { dest = r.native(); }
    static Color read(const Color4& c) { return {c.r, c.g, c.b, c.a}; }
    static void write(Color4& dest, const Color& c) {
        dest = {component(c.r), component(c.g), component(c.b), component(c.a)};
    }
    static std::vector<double> read(const std::array<float, 9>& uv) {
        return {uv.begin(), uv.end()};
    }
    static void write(std::array<float, 9>& uv, const std::vector<double>& values) {
        if (values.size() != uv.size()) throw std::invalid_argument("expected nine UV coefficients");
        std::transform(values.begin(), values.end(), uv.begin(), component);
    }
    static std::vector<bool> read(const std::array<bool, 3>& axes) {
        return std::vector<bool>(axes.begin(), axes.end());
    }
    static void write(std::array<bool, 3>& axes, const std::vector<bool>& values) {
        if (values.size() != axes.size()) throw std::invalid_argument("expected three axis flags");
        std::copy(values.begin(), values.end(), axes.begin());
    }
    template <class T>
    static auto read(const std::optional<T>& value) {
        std::optional<std::remove_cvref_t<decltype(read(*value))>> result;
        if (value) result.emplace(read(*value));
        return result;
    }
    template <class T, class Wire>
        requires (!std::is_same_v<T, Wire>)
    static void write(std::optional<T>& dest, const std::optional<Wire>& value) {
        if (value) write(dest.emplace(), *value);
        else dest.reset();
    }
};

void register_sdk_values(Reflection::Registration& batch) {
    batch.enumeration<AssetState>("AssetState")
        .value("Queued", AssetState::Queued)
        .value("Loading", AssetState::Loading)
        .value("Ready", AssetState::Ready)
        .value("Failed", AssetState::Failed);
    batch.enumeration<BodyType>("BodyType")
        .value("Static", BodyType::Static)
        .value("Dynamic", BodyType::Dynamic)
        .value("Phantom", BodyType::Phantom)
        .value("Kinematic", BodyType::Kinematic);
    batch.enumeration<Status>("Status")
        .value("Ok", Status::Ok)
        .value("InvalidArgument", Status::InvalidArgument)
        .value("WrongThread", Status::WrongThread)
        .value("StaleHandle", Status::StaleHandle)
        .value("NotFound", Status::NotFound)
        .value("Unsupported", Status::Unsupported)
        .value("IoError", Status::IoError)
        .value("OutOfMemory", Status::OutOfMemory)
        .value("ShuttingDown", Status::ShuttingDown)
        .value("Internal", Status::Internal)
        .value("NotReady", Status::NotReady);
    batch.reflect<Transform, SdkReflection>();
    batch.reflect<Aabb, SdkReflection>("Bounds");
    batch.reflect<AssetSummary, SdkReflection>();
    batch.reflect<Pose, SdkReflection>();
    batch.reflect<View, SdkReflection>();
    batch.reflect<Projection, SdkReflection>();
    batch.reflect<EnvironmentDesc, SdkReflection>("Environment");
    batch.reflect<MechanicsState, SdkReflection>();
    batch.reflect<AnimationClipInfo, SdkReflection>();
    batch.reflect<AnimationState, SdkReflection>();
    batch.reflect<MaterialOverride, SdkReflection>("Material");
    batch.reflect<GeometryDesc, SdkReflection>();
    batch.function("geometry_desc", &make_desc<GeometryDesc>);
    batch.reflect<MechanicsDesc, SdkReflection>();
    batch.function("mechanics_desc", &make_desc<MechanicsDesc>);
    batch.reflect<MaterialTexture, SdkReflection>();
    batch.function("material_texture", &make_desc<MaterialTexture>);
    batch.reflect<MaterialSlot, SdkReflection>();
    batch.function("material_slot", &make_desc<MaterialSlot>);
    batch.reflect<PrincipledDesc, SdkReflection>();
    batch.function("principled_desc", &make_desc<PrincipledDesc>);
    batch.reflect<ActorDesc, SdkReflection>();
    batch.function("actor_desc", &make_desc<ActorDesc>);
    batch.reflect<CameraDesc, SdkReflection>();
    batch.function("camera_desc", &make_desc<CameraDesc>);
    batch.function("environment_desc", &make_desc<EnvironmentDesc>);
    batch.reflect<EngineState>();
    batch.reflect<MoveInput, SdkReflection>();
    batch.function("move_input", +[] { return MoveInput{}; });
    batch.reflect<SoundDesc, SdkReflection>();
    batch.function("sound_desc", &make_desc<SoundDesc>);
    batch.reflect<MoveState, SdkReflection>();
    batch.reflect<VisionSettings>();
    batch.reflect<ScreenshotState>();
    batch.reflect<TriggerEvent>();
    batch.reflect<ActorEvent>();
    batch.function("engine.state", &engine_state);
    batch.object_type<ModelEntry>("Model", [](const ModelEntry& item) {
        return scene_alive(item.scene) && lookup_model(item.scene, item.id).get() == &item;
    })
        .property("id", &ModelEntry::identity)
        .property("state", &ModelEntry::state)
        .method("release", &ModelEntry::release);
}

void register_scene_objects(Reflection::Registration& batch) {
    batch.reflect<Vec3>();
    batch.function("vec3", +[](double x, double y, double z) { return Vec3{x, y, z}; })
        .param("x", 0.).param("y", 0.).param("z", 0.);

    batch.reflect<Rotation>("Rotation", {{"unit", "radians"}});
    batch.function("rotation", +[](double pitch, double yaw, double roll) { return Rotation{pitch, yaw, roll}; })
        .param("pitch", 0.).param("yaw", 0.).param("roll", 0.);
    batch.function("transform", +[](Vec3 position, Rotation rotation, Vec3 scale) {
        return Transform{position.native(), rotation.native(), scale.native()};
    }).param("position", Vec3{}).param("rotation", Rotation{}).param("scale", Vec3{1, 1, 1});

    batch.reflect<Color>();
    batch.function("color", +[](double r, double g, double b, double a) { return Color{r, g, b, a}; })
        .param("r", 1.).param("g", 1.).param("b", 1.).param("a", 1.);
    register_sdk_values(batch);
    batch.function("material", +[](const std::string& name) {
        MaterialOverride value;
        value.name = name;
        return value;
    }).param("name", "*");

    batch.object_type<ActorEntry>("Actor", [](const ActorEntry& item) {
        return scene_alive(item.scene) && item.actor;
    })
        .property("id", &ActorEntry::identity)
        .property("guid", &ActorEntry::guid)
        .property("name", &ActorEntry::name, &ActorEntry::rename)
        .property("visible", &ActorEntry::visible, &ActorEntry::show)
        .property("position", &ActorEntry::position, &ActorEntry::move)
        .property("rotation", &ActorEntry::rotation, &ActorEntry::set_rotation)
        .property("transform", &ActorEntry::transform, &ActorEntry::set_transform)
        .property("model_path", &ActorEntry::model_path)
        .property("bounds", &ActorEntry::bounds)
        .property("asset_state", &ActorEntry::asset_state)
        .property("animation", &ActorEntry::animation)
        .property("mechanics", &ActorEntry::mechanics, &ActorEntry::set_mechanics)
        .property("move_state", &ActorEntry::move_state)
        .property("has_body", &ActorEntry::has_body)
        .property("materials", &ActorEntry::materials, &ActorEntry::set_materials)
        .property("material_count", &ActorEntry::material_count)
        .method("move", &ActorEntry::submit_move).param("input")
        .method("set_matrix", &ActorEntry::set_matrix).param("matrix")
        .method("play_animation", &ActorEntry::play_animation).param("clip").param("blend_seconds", 0.2)
        .method("pause_animation", &ActorEntry::pause_animation).param("paused")
        .method("stop_animation", &ActorEntry::stop_animation)
        .method("set_animation_speed", &ActorEntry::set_animation_speed).param("speed")
        .method("set_animation_loop", &ActorEntry::set_animation_loop).param("loop")
        .method("material", &ActorEntry::material).param("index")
        .method("set_material", &ActorEntry::set_material).param("material")
        .method("destroy", &ActorEntry::destroy);

    batch.object_type<CameraEntry>("Camera", [](const CameraEntry& item) {
        return scene_alive(item.scene) && item.camera;
    })
        .property("id", &CameraEntry::identity)
        .property("active", &CameraEntry::active)
        .property("pose", &CameraEntry::pose, &CameraEntry::set_pose)
        .property("view", &CameraEntry::view, &CameraEntry::set_view)
        .property("projection", &CameraEntry::projection, &CameraEntry::set_projection)
        .property("vision", &CameraEntry::vision, &CameraEntry::set_vision)
        .property("position", &CameraEntry::position, &CameraEntry::move)
        .property("fov", &CameraEntry::fov, &CameraEntry::set_fov).meta("unit", "degrees")
        .method("activate", &CameraEntry::activate)
        .method("destroy", &CameraEntry::destroy);

    batch.object_type<SceneEntry>("Scene", [](const SceneEntry& item) {
        return static_cast<bool>(item.scene);
    })
        .property("id", &SceneEntry::identity)
        .property("name", &SceneEntry::name, &SceneEntry::rename)
        .property("enabled", &SceneEntry::enabled, &SceneEntry::set_enabled)
        .property("simulation_enabled", &SceneEntry::simulation, &SceneEntry::set_simulation)
        .property("assets", &SceneEntry::assets)
        .property("environment", &SceneEntry::environment, &SceneEntry::set_environment)
        .property("has_authored_lighting", &SceneEntry::has_authored_lighting)
        .property("bounds", &SceneEntry::bounds)
        .property("models", &SceneEntry::models)
        .property("actors", &SceneEntry::actors)
        .property("cameras", &SceneEntry::cameras)
        .property("active_camera", &SceneEntry::active_camera)
        .property("actor_count", &SceneEntry::actor_count)
        .property("camera_count", &SceneEntry::camera_count)
        .method("model", &SceneEntry::find_model).param("id")
        .method("import_model", &SceneEntry::import_model)
            .param("path").param("scale", 1.).param("import_flags", 0u)
        .method("camera_by_id", &SceneEntry::camera_by_id).param("id")
        .method("request_screenshot", &SceneEntry::request_screenshot)
            .param("path").param("camera", 0u).param("render_frames", 0u)
            .param("warmup_frames", 0u).param("timings_path", "")
        .method("screenshot_state", &SceneEntry::screenshot_state).param("id")
        .method("create_trigger", &SceneEntry::create_trigger)
            .param("target").param("radius").param("name", "")
        .method("destroy_trigger", &SceneEntry::destroy_trigger).param("trigger")
        .method("play_sound", &SceneEntry::play_sound).param("desc").param("source", 0u)
        .method("poll_actor_events", &SceneEntry::poll_actor_events)
        .method("poll_triggers", &SceneEntry::poll_triggers).param("observer")
        .method("create_actor", &SceneEntry::create_actor).param("name", "").param("guid", "")
            .param("desc", make_desc<ActorDesc>())
        .method("actor_by_id", &SceneEntry::actor_by_id).param("id")
        .method("actor_by_guid", &SceneEntry::actor_by_guid).param("guid")
        .method("create_camera", &SceneEntry::create_camera).param("desc", make_desc<CameraDesc>())
        .method("destroy", &SceneEntry::destroy);
    batch.function("engine.scenes", &scenes);
    batch.function("engine.create_scene", &create_scene).param("name", "");
    batch.function("scene.get", &get_scene).param("scene");
}

}  // namespace

bool register_scene_bridge() { return register_scene_bridge(Reflection::runtime_registry()); }

bool register_scene_bridge(Reflection::Registry& registry) {
    if (g_owner.ok()) {
        return false;
    }
    // The inspector sees data, not operations or runtime identity handles.
    Reflection::Registration batch{[](Reflection::DeclarationKind kind, std::string_view, std::string_view name) {
        using enum Reflection::DeclarationKind;
        if (kind == Function || kind == Method || (kind == Property && (name == "id" || name == "has_authored_lighting")))
            return Reflection::Access::Api;
        return Reflection::Access::All;
    }};
    register_scene_objects(batch);
    // ---- engine ---------------------------------------------------------------
    batch.function("engine.info", &do_engine_info);
    batch.function("engine.exit", &do_engine_exit);
    batch.function("engine.flush", &do_engine_flush);
    batch.function("texture.import", &do_texture_import).param("path");

    // ---- scene ----------------------------------------------------------------
    batch.function("scene.revision", +[] { return scene_revision.load(); });
    batch.function("scene.list", &do_scene_list);
    batch.function("scene.create", &do_scene_create).param("name", std::string{});
    batch.function("scene.destroy", &do_scene_destroy).param("scene");
    batch.function("scene.info", &do_scene_info).param("scene");
    batch.function("scene.create_trigger", &do_scene_create_trigger)
        .param("scene")
        .param("actor")
        .param("radius")
        .param("name");
    batch.function("scene.destroy_trigger", &do_scene_destroy_trigger)
        .param("scene")
        .param("id");
    batch.function("scene.poll_triggers", &do_scene_poll_triggers)
        .param("scene")
        .param("observer");
    batch.function("scene.assets", &do_scene_assets).param("scene");
    batch.function("scene.set_environment", &do_scene_set_environment)
        .param("scene")
        .param("environment");
    batch.function("scene.environment", &do_scene_environment).param("scene");
    batch.function("scene.play_sound", &do_scene_play_sound)
        .param("scene")
        .param("desc");
    batch.function("scene.stop_sound", &do_scene_stop_sound)
        .param("scene")
        .param("sound");
    batch.function("scene.sound_count", &do_scene_sound_count).param("scene");
    batch.function("scene.request_screenshot", &do_scene_request_screenshot)
        .param("scene")
        .param("desc");
    batch.function("scene.screenshot_state", &do_scene_screenshot_state)
        .param("scene")
        .param("screenshot");

    // ---- actor ----------------------------------------------------------------
    batch.function("scene.poll_actor_events", &do_scene_poll_actor_events)
        .param("scene");
    batch.function("actor.list", &do_actor_list).param("scene");
    batch.function("actor.create", &do_actor_create).param("scene").param("desc");
    batch.function("actor.destroy", &do_actor_destroy).param("scene").param("actor");
    batch.function("actor.info", &do_actor_info).param("scene").param("actor");
    batch.function("actor.set_transform", &do_actor_set_transform)
        .param("scene")
        .param("actor")
        .param("transform");
    batch.function("actor.set_matrix", &do_actor_set_matrix)
        .param("scene")
        .param("actor")
        .param("matrix");
    batch.function("actor.transform", &do_actor_transform)
        .param("scene")
        .param("actor");
    batch.function("actor.set_visible", &do_actor_set_visible)
        .param("scene")
        .param("actor")
        .param("visible");
    batch.function("actor.set_name", &do_actor_set_name)
        .param("scene")
        .param("actor")
        .param("name");
    batch.function("actor.set_materials", &do_actor_set_materials)
        .param("scene")
        .param("actor")
        .param("materials");
    batch.function("actor.bounds", &do_actor_bounds).param("scene").param("actor");
    batch.function("actor.asset_state", &do_actor_asset_state)
        .param("scene")
        .param("actor");
    batch.function("actor.animation_state", &do_actor_animation_state)
        .param("scene")
        .param("actor");
    batch.function("actor.mechanics", &do_actor_mechanics)
        .param("scene")
        .param("actor");
    batch.function("actor.set_mechanics", &do_actor_set_mechanics)
        .param("scene")
        .param("actor")
        .param("state");
    batch.function("actor.move", &do_actor_move)
        .param("scene")
        .param("actor")
        .param("input");
    batch.function("actor.move_state", &do_actor_move_state)
        .param("scene")
        .param("actor");
    batch.function("actor.set_foot_plant", &do_actor_set_foot_plant)
        .param("scene")
        .param("actor")
        .param("bone")
        .param("chain_length", std::int64_t{3})
        .param("damping", 0.88)
        .param("weight_decay", 0.8);
    batch.function("actor.clear_foot_plant", &do_actor_clear_foot_plant)
        .param("scene")
        .param("actor")
        .param("bone");
    batch.function("actor.play_animation", &do_actor_play_animation)
        .param("scene")
        .param("actor")
        .param("clip")
        .param("blend_seconds", 0.2);
    batch.function("actor.pause_animation", &do_actor_pause_animation)
        .param("scene")
        .param("actor")
        .param("paused");
    batch.function("actor.stop_animation", &do_actor_stop_animation)
        .param("scene")
        .param("actor");
    batch.function("actor.set_animation_speed", &do_actor_set_animation_speed)
        .param("scene")
        .param("actor")
        .param("speed");
    batch.function("actor.set_animation_loop", &do_actor_set_animation_loop)
        .param("scene")
        .param("actor")
        .param("loop");

    // ---- camera ---------------------------------------------------------------
    batch.function("camera.list", &do_camera_list).param("scene");
    batch.function("camera.create", &do_camera_create)
        .param("scene")
        .param("desc", Json::object())
        .meta("js.async", true);
    batch.function("camera.destroy", &do_camera_destroy)
        .param("scene")
        .param("camera");
    batch.function("camera.info", &do_camera_info).param("scene").param("camera");
    batch.function("camera.set_pose", &do_camera_set_pose)
        .param("scene")
        .param("camera")
        .param("pose");
    batch.function("camera.set_view", &do_camera_set_view)
        .param("scene")
        .param("camera")
        .param("view");
    batch.function("camera.set_projection", &do_camera_set_projection)
        .param("scene")
        .param("camera")
        .param("projection");
    batch.function("camera.vision", &do_camera_vision)
        .param("scene")
        .param("camera");
    batch.function("camera.set_vision", &do_camera_set_vision)
        .param("scene")
        .param("camera")
        .param("settings");
    batch.function("camera.set_active", &do_camera_set_active)
        .param("scene")
        .param("camera");

    // ---- model ----------------------------------------------------------------
    batch.function("model.import", &do_model_import)
        .param("scene")
        .param("path")
        .param("desc", Json::object());
    batch.function("model.state", &do_model_state).param("scene").param("model");
    batch.function("model.release", &do_model_release).param("scene").param("model");

    g_owner = registry.commit(std::move(batch));
    return g_owner.ok();
}

void unregister_scene_bridge() { g_owner.reset(); }

}  // namespace Corona::Sdk::Bridge
