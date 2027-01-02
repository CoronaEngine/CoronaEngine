#include "registration.h"

#include "objects.h"
#include <scene_events.h>
#include <mutex>
#include <unordered_map>
#include "values.h"

#include <reflection/core/reflection.h>
#include <nlohmann/json.hpp>

namespace Corona::Sdk::SceneReflection {
void register_sdk_values(Reflection::Registration& batch);

namespace {
Reflection::RegistrationResult owner;

// The Python plugin lives in a separate module. Only plain reflected values
// cross that boundary. Engine delivery never runs Python on the host thread.
struct Inbox {
    SceneSubscription subscription;
    SceneChanges batch;
};
std::mutex inbox_mutex;
std::unordered_map<uint64_t, Inbox> inboxes;
uint64_t next_inbox = 0;

uint64_t subscribe_changes(int64_t scene) {
    const auto entry = get_scene(scene).lock();
    if (!entry) throw std::runtime_error("Unknown scene");
    std::lock_guard lock(inbox_mutex);
    const auto id = ++next_inbox;
    auto token = subscribe_scene(entry->scene, [id](const SceneChanges& delta) {
        std::lock_guard guard(inbox_mutex);
        const auto it = inboxes.find(id);
        if (it == inboxes.end()) return;
        auto& pending = it->second.batch;
        pending.sequence = delta.sequence;
        if (delta.reset_required || pending.events.size() + delta.events.size() > 1024) {
            pending.reset_required = true;
            pending.events.clear();
        }
        for (const auto& event : delta.events)
            if (!pending.reset_required || event.kind == "SceneReset") pending.events.push_back(event);
    });
    if (!token) throw std::runtime_error("Expired scene");
    inboxes.emplace(id, Inbox{std::move(token), {}});
    return id;
}

SceneChanges take_changes(uint64_t id) {
    std::lock_guard lock(inbox_mutex);
    return std::exchange(inboxes.at(id).batch, SceneChanges{});
}

void unsubscribe_changes(uint64_t id) {
    std::lock_guard lock(inbox_mutex);
    inboxes.erase(id);
}

void register_scene_objects(Reflection::Registration& batch) {
    batch.reflect<Vec3>().meta("tuple", true)
        .constructor("vec3", +[](double x, double y, double z) { return Vec3{x, y, z}; })
        .param("x", 0.).param("y", 0.).param("z", 0.);

    batch.reflect<Rotation>("Rotation", {{"unit", "radians"}})
        .constructor("rotation", +[](double pitch, double yaw, double roll) { return Rotation{pitch, yaw, roll}; })
        .param("pitch", 0.).param("yaw", 0.).param("roll", 0.);
    batch.reflect<Color>().meta("tuple", true)
        .constructor("color", +[](double r, double g, double b, double a) { return Color{r, g, b, a}; })
        .param("r", 1.).param("g", 1.).param("b", 1.).param("a", 1.);
    register_sdk_values(batch);
    // Members inherit their owner's exposure unless explicitly opted out.
    batch.object_type<ModelEntry>("Model", [](const ModelEntry& item) {
        return item.alive();
    }).meta("editor", true)
        .property("id", &ModelEntry::identity)
        .members<&ModelEntry::state, &ModelEntry::release>();

    batch.object_type<ActorEntry>("Actor", [](const ActorEntry& item) {
        return scene_alive(item.scene) && item.actor;
    }).meta("editor", true)
        .property("id", &ActorEntry::identity)
        .members<&ActorEntry::guid,
                 &ActorEntry::name, &ActorEntry::set_name,
                 &ActorEntry::visible, &ActorEntry::set_visible,
                 &ActorEntry::position, &ActorEntry::set_position,
                 &ActorEntry::rotation, &ActorEntry::set_rotation,
                 &ActorEntry::transform, &ActorEntry::set_transform>()
        .property<&ActorEntry::model_path>().meta("editor", false)
        .members<&ActorEntry::bounds, &ActorEntry::asset_state, &ActorEntry::animation,
                 &ActorEntry::mechanics, &ActorEntry::set_mechanics,
                 &ActorEntry::move_state, &ActorEntry::has_body,
                 &ActorEntry::materials, &ActorEntry::set_materials>()
        .property<&ActorEntry::material_count>().meta("editor", false)
        .reflect<&ActorEntry::set_foot_plant>().meta("mcp_scope", "footPlant")
            .param("bone").param("chain_length", 3).param("damping", 0.88).param("weight_decay", 0.8)
        .reflect<&ActorEntry::clear_foot_plant>().meta("mcp_scope", "footPlant").param("bone")
        .method("move", &ActorEntry::submit_move).param("input")
        .reflect<&ActorEntry::set_matrix>().meta("editor", false).param("matrix")
        .reflect<&ActorEntry::play_animation>().meta("mcp_scope", "animation").param("clip").param("blend_seconds", 0.2)
        .reflect<&ActorEntry::pause_animation>().meta("mcp_scope", "animation").param("paused")
        .reflect<&ActorEntry::stop_animation>().meta("mcp_scope", "animation")
        .reflect<&ActorEntry::set_animation_speed>().meta("mcp_scope", "animation").param("speed")
        .reflect<&ActorEntry::set_animation_loop>().meta("mcp_scope", "animation").param("loop")
        .reflect<&ActorEntry::material>().meta("editor", false).param("index")
        .reflect<&ActorEntry::set_material>().meta("editor", false).param("material")
        .reflect<&ActorEntry::destroy>();

    batch.object_type<CameraEntry>("Camera", [](const CameraEntry& item) {
        return scene_alive(item.scene) && item.camera;
    }).meta("editor", true)
        .property("id", &CameraEntry::identity)
        .members<&CameraEntry::active,
                 &CameraEntry::pose, &CameraEntry::set_pose,
                 &CameraEntry::view, &CameraEntry::set_view,
                 &CameraEntry::projection, &CameraEntry::set_projection,
                 &CameraEntry::vision, &CameraEntry::set_vision>()
        .property<&CameraEntry::position, &CameraEntry::set_position>().meta("editor", false)
        .property<&CameraEntry::fov, &CameraEntry::set_fov>().meta("editor", false).meta("unit", "degrees")
        .reflect<&CameraEntry::vision_parameters>().meta("editor", false)
        .reflect<&CameraEntry::apply_vision>().meta("editor", false).param("settings").param("overrides")
        .members<&CameraEntry::activate, &CameraEntry::destroy>();

    batch.object_type<SceneEntry>("Scene", [](const SceneEntry& item) {
        return static_cast<bool>(item.scene);
    }).meta("editor", true)
        .property("id", &SceneEntry::identity)
        .members<&SceneEntry::name, &SceneEntry::set_name,
                 &SceneEntry::enabled, &SceneEntry::set_enabled,
                 &SceneEntry::simulation_enabled, &SceneEntry::set_simulation_enabled>()
        .property<&SceneEntry::assets>().meta("editor", false)
        .members<&SceneEntry::environment, &SceneEntry::set_environment,
                 &SceneEntry::has_authored_lighting>()
        .property<&SceneEntry::bounds>().meta("editor", false)
        .members<&SceneEntry::models, &SceneEntry::actors, &SceneEntry::cameras,
                 &SceneEntry::active_camera, &SceneEntry::actor_count, &SceneEntry::camera_count>()
        .method("model", &SceneEntry::find_model).param("id")
        .reflect<&SceneEntry::import_model>()
            .param("path").param("scale", 1.).param("import_flags", 0u)
        .reflect<&SceneEntry::camera_by_id>().param("id")
        .reflect<&SceneEntry::request_screenshot>()
            .param("path").param("camera", 0u).param("render_frames", 0u)
            .param("warmup_frames", 0u).param("timings_path", "")
        .reflect<&SceneEntry::screenshot_state>().param("id")
        .reflect<&SceneEntry::create_trigger>().meta("editor", false)
            .param("target").param("radius").param("name", "")
        .reflect<&SceneEntry::destroy_trigger>().meta("editor", false).param("trigger")
        .property<&SceneEntry::sound_count>()
        .reflect<&SceneEntry::stop_sound>().meta("mcp_scope", "audio").param("sound")
        .reflect<&SceneEntry::apply_lighting>().meta("editor", false).param("environment").param("lighting")
        .reflect<&SceneEntry::play_sound>().param("desc").param("source", 0u)
        .reflect<&SceneEntry::changes_since>().param("sequence")
        .reflect<&SceneEntry::poll_actor_events>().meta("editor", false)
        .reflect<&SceneEntry::poll_triggers>().meta("editor", false).param("observer")
        .reflect<&SceneEntry::create_actor>().param("name", "").param("guid", "")
            .param("desc", make_desc<ActorDesc>())
        .reflect<&SceneEntry::actor_by_id>().param("id")
        .reflect<&SceneEntry::actor_by_guid>().param("guid")
        .reflect<&SceneEntry::create_camera>().param("desc", make_desc<CameraDesc>())
        .reflect<&SceneEntry::destroy>().meta("blueprint", false);
    batch.function("engine.scenes", &scenes).meta("editor", true);
    batch.function("engine.create_scene", &create_scene).param("name", "").meta("editor", true);
    batch.function("scene.get", &get_scene).param("scene").meta("editor", true);
}

}  // namespace

bool install() { return install(Reflection::runtime_registry()); }

bool install(Reflection::Registry& registry) {
    if (owner.ok()) {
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
    batch.function("engine.exit", &request_exit);
    batch.function("texture.import", &import_texture).param("path");
    batch.function("scene.subscribe_changes", &subscribe_changes).param("scene");
    batch.function("scene.take_changes", &take_changes).param("subscription");
    batch.function("scene.unsubscribe_changes", &unsubscribe_changes).param("subscription");
    batch.function("scene.revision", &revision).meta("editor", true);
    batch.function("scene.exchange_operation_id", &exchange_operation_id).param("id");
    owner = registry.commit(std::move(batch));
    return owner.ok();
}

void uninstall() {
    owner.reset();
    std::lock_guard lock(inbox_mutex);
    inboxes.clear();
}

}  // namespace Corona::Sdk::SceneReflection
