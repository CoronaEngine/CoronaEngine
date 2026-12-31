#include "objects.h"

#include <resource/resource_manager.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace Corona::Sdk::SceneReflection {
namespace {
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
// 前端拿到的 model id 是对象表里的小整数；SDK 要的是引擎的 64 位 ModelId。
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
    if (!state.scenes.contains(scene_id) || !actor) fail("actor or scene expired during creation");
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
    // A create may have waited for the DAG while a concurrent destroy retired
    // this scene. Never put a late handle back into the object tables.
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

std::uint32_t checked_id(std::int64_t value) {
    if (!std::in_range<std::uint32_t>(value)) fail("id is out of range");
    return static_cast<std::uint32_t>(value);
}

template<class Entry>
std::weak_ptr<Entry> reference(const std::unordered_map<uint32_t, std::shared_ptr<Entry>>& entries, uint32_t id) {
    std::lock_guard lock(tables().mutex);
    return entries.at(id);
}

}  // namespace

uint64_t revision() { return scene_revision.load(); }

EngineState engine_state() {
    auto& engine = Engine::instance();
    return {"0.5.0", static_cast<bool>(engine), engine.should_exit()};
}

void request_exit() { Engine::instance().request_exit(); }

void flush() { check(Engine::instance().flush(), "flush"); }

std::uint64_t import_texture(const std::string& path) {
    try {
        // MaterialTexture::resource_id must receive all 64 bits, including the high bit.
        return Corona::Resource::ResourceManager::get_instance().import_sync(std::filesystem::u8path(path));
    } catch (const std::exception& error) {
        fail(std::string("texture.import: ") + error.what());
    }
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

std::weak_ptr<SceneEntry> create_scene(const std::string& name) {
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
    return reference(state.scenes, id);
}

void SceneEntry::destroy() {
    {
        auto& state = tables();
        std::lock_guard<std::mutex> lock(state.mutex);
        const auto found = state.scenes.find(id);
        if (found == state.scenes.end()) {
            fail("unknown scene " + std::to_string(id));
        }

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

std::vector<TriggerEvent> SceneEntry::poll_triggers(uint32_t observer) {
    return scene.poll_triggers(actor_or_throw(observer, id));
}

uint64_t SceneEntry::play_sound(SoundDesc sound, uint32_t source) {
    if (sound.path.empty()) fail("sound.path is required");
    if (source) sound.source = actor_or_throw(source, id).id();
    return unwrap(scene.play_sound(sound), "play_sound").bits;
}

void SceneEntry::stop_sound(uint64_t sound) {
    check(scene.stop_sound(SoundId{sound}), "stop_sound");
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

ScreenshotState SceneEntry::screenshot_state(uint64_t bits) const {
    auto state = scene.screenshot_state(ScreenshotId{bits});
    if (state.status == Status::StaleHandle) fail("screenshot id is stale");
    return state;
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

uint32_t create_actor_entry(uint32_t scene_id, ActorDesc desc) {
    Scene scene = scene_or_throw(scene_id);

    if (desc.geometry.has_value() && desc.geometry->model_id != 0) {
        // 句柄回译：前端拿到的是对象表里的小整数，SDK 要引擎的 64 位 ModelId。
        desc.geometry->model_id =
            model_or_throw(scene_id, checked_id(desc.geometry->model_id))->model.bits;
    }
    Actor actor = unwrap(scene.create_actor(desc), "create_actor");
    const auto id = actor_id_for(scene_id, actor);
    ++scene_revision;
    return id;
}

void ActorEntry::destroy() {
    check(scene_or_throw(scene).destroy_actor(actor), "destroy_actor");
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.actors.erase(id);
    ++scene_revision;
}

void ActorEntry::set_matrix(const std::vector<double>& values) {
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

void ActorEntry::submit_move(const MoveInput& input) {
    check(actor.move(input), "move");
}

void ActorEntry::set_foot_plant(const std::string& bone, int chain_length, double damping, double weight_decay) {
    if (chain_length < 0 || chain_length > 64) fail("chain_length is out of range");
    check(actor.set_foot_plant(bone, chain_length, component(damping), component(weight_decay)), "set_foot_plant");
}

void ActorEntry::clear_foot_plant(const std::string& bone) {
    check(actor.clear_foot_plant(bone), "clear_foot_plant");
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

uint32_t create_camera_entry(uint32_t scene_id, const CameraDesc& desc) {
    Scene scene = scene_or_throw(scene_id);
    Camera camera = unwrap(scene.create_camera(desc), "create_camera");
    return camera_id_for(scene_id, camera);
}

void CameraEntry::destroy() {
    check(scene_or_throw(scene).destroy_camera(camera), "destroy_camera");
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.cameras.erase(id);
}

std::shared_ptr<ModelEntry> import_entry(uint32_t scene, const std::string& path, const GeometryDesc& desc) {
    auto model = unwrap(scene_or_throw(scene).import_model(path, desc), "import_model");
    auto& state = tables();
    std::lock_guard lock(state.mutex);
    const auto id = state.allocate();
    if (!state.scenes.contains(scene)) fail("scene expired during model import");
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

void SceneEntry::set_name(const std::string& name) {
    check(scene.set_name(name), "set_name");
    ++scene_revision;
}

void SceneEntry::set_enabled(bool value) {
    check(scene.set_enabled(value), "set_enabled");
    ++scene_revision;
}

void SceneEntry::set_simulation_enabled(bool value) {
    check(scene.set_simulation_enabled(value), "set_simulation_enabled");
    ++scene_revision;
}

std::weak_ptr<ActorEntry> SceneEntry::create_actor(const std::string& name, const std::string& guid,
                                                    ActorDesc desc) {
    if (!name.empty()) desc.name = name;
    if (!guid.empty()) desc.guid = guid;
    return reference(tables().actors, create_actor_entry(id, std::move(desc)));
}

std::vector<std::weak_ptr<ActorEntry>> SceneEntry::create_actors(std::vector<ActorDesc> descriptions) {
    auto world = scene_or_throw(id);
    for (auto& desc : descriptions) {
        if (desc.geometry && desc.geometry->model_id) {
            desc.geometry->model_id = model_or_throw(id, checked_id(desc.geometry->model_id))->model.bits;
        }
    }
    auto created = unwrap(world.create_actors(descriptions), "create_actors");
    std::vector<std::weak_ptr<ActorEntry>> result;
    result.reserve(created.size());
    for (const auto& actor : created) {
        result.push_back(reference(tables().actors, actor_id_for(id, actor)));
    }
    scene_revision += created.size();
    return result;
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

void ActorEntry::set_name(const std::string& name) {
    check(actor.set_name(name), "set_name");
    ++scene_revision;
}

void ActorEntry::set_visible(bool value) {
    check(actor.set_visible(value), "set_visible");
    ++scene_revision;
}

void ActorEntry::set_position(Vec3 p) {
    auto transform = actor.transform();
    transform.position = p.native();
    check(actor.set_transform(transform), "set_transform");
}

void ActorEntry::set_mechanics(const MechanicsState& v) { check(actor.set_mechanics(v), "set_mechanics"); }
void SceneEntry::set_environment(const EnvironmentState& v) { check(scene.set_environment(v), "set_environment"); }

// Archive graphs arrive as structured ABI values. Only the renderer-facing
// SDK overloads require text. Omission preserves a setting, an empty map resets it.
void SceneEntry::apply_lighting(const EnvironmentState& environment, const Reflection::Data& lighting) {
    if (!lighting.is_object()) fail("expected lighting graph");
    check(scene.set_environment(environment, lighting.dump()), "set_environment");
}

Reflection::Data CameraEntry::vision_parameters() const {
    return Reflection::Data::parse(camera.vision_parameters());
}

void CameraEntry::apply_vision(const VisionSettings& settings, const Reflection::Data& overrides) {
    if (!overrides.is_object()) fail("expected vision overrides");
    auto read = [&](const char* key) {
        auto it = overrides.find(key);
        return it == overrides.end() ? std::string{} : it->dump();
    };
    const auto toggle = [&](const char* key) -> std::optional<bool> {
        const auto it = overrides.find(key);
        if (it == overrides.end()) return std::nullopt;
        if (!it->is_boolean()) fail(std::string(key) + " must be a boolean");
        return it->get<bool>();
    };
    check(camera.set_vision(settings, read("restir_settings"), read("reblur_settings"),
                            toggle("accumulation"), toggle("super_resolution"), toggle("frame_generation")),
          "set_vision");
}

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

void CameraEntry::set_position(Vec3 p) {
    auto pose = camera.pose();
    pose.position = p.native();
    set_pose(pose);
}

void CameraEntry::activate() { check(scene_or_throw(scene).set_active_camera(camera), "set_active_camera"); }

bool ModelEntry::alive() const { return scene_alive(scene) && lookup_model(scene, id).get() == this; }

bool scene_alive(uint32_t id) {
    auto& state = tables();
    std::lock_guard lock(state.mutex);
    const auto it = state.scenes.find(id);
    return it != state.scenes.end() && it->second->scene;
}


}  // namespace Corona::Sdk::SceneReflection
