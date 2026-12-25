#include "registration.h"

#include "objects.h"
#include "values.h"

#include <services/reflection/reflection.h>
#include <nlohmann/json.hpp>

namespace Corona::Sdk::SceneReflection {
void register_sdk_values(Reflection::Registration& batch);

namespace {
Reflection::RegistrationResult owner;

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
    // The editor imports public members of granted object types. Keep
    // operations reserved for runtime scripts out of that view.
    batch.object_type<ModelEntry>("Model", [](const ModelEntry& item) {
        return item.alive();
    })
        .property("id", &ModelEntry::identity)
        .property("state", &ModelEntry::state)
        .method("release", &ModelEntry::release);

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
        .property("model_path", &ActorEntry::model_path).meta("editor", false)
        .property("bounds", &ActorEntry::bounds)
        .property("asset_state", &ActorEntry::asset_state)
        .property("animation", &ActorEntry::animation)
        .property("mechanics", &ActorEntry::mechanics, &ActorEntry::set_mechanics)
        .property("move_state", &ActorEntry::move_state)
        .property("has_body", &ActorEntry::has_body)
        .property("materials", &ActorEntry::materials, &ActorEntry::set_materials)
        .property("material_count", &ActorEntry::material_count).meta("editor", false)
        .method("set_foot_plant", &ActorEntry::set_foot_plant)
            .param("bone").param("chain_length", 3).param("damping", 0.88).param("weight_decay", 0.8)
        .method("clear_foot_plant", &ActorEntry::clear_foot_plant).param("bone")
        .method("move", &ActorEntry::submit_move).param("input")
        .method("set_matrix", &ActorEntry::set_matrix).meta("editor", false).param("matrix")
        .method("play_animation", &ActorEntry::play_animation).param("clip").param("blend_seconds", 0.2)
        .method("pause_animation", &ActorEntry::pause_animation).param("paused")
        .method("stop_animation", &ActorEntry::stop_animation)
        .method("set_animation_speed", &ActorEntry::set_animation_speed).param("speed")
        .method("set_animation_loop", &ActorEntry::set_animation_loop).param("loop")
        .method("material", &ActorEntry::material).meta("editor", false).param("index")
        .method("set_material", &ActorEntry::set_material).meta("editor", false).param("material")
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
        .property("position", &CameraEntry::position, &CameraEntry::move).meta("editor", false)
        .property("fov", &CameraEntry::fov, &CameraEntry::set_fov).meta("editor", false).meta("unit", "degrees")
        .reflect("apply_vision", &CameraEntry::apply_vision).meta("editor", false).param("settings").param("overrides")
        .method("activate", &CameraEntry::activate)
        .method("destroy", &CameraEntry::destroy);

    batch.object_type<SceneEntry>("Scene", [](const SceneEntry& item) {
        return static_cast<bool>(item.scene);
    })
        .property("id", &SceneEntry::identity)
        .property("name", &SceneEntry::name, &SceneEntry::rename)
        .property("enabled", &SceneEntry::enabled, &SceneEntry::set_enabled)
        .property("simulation_enabled", &SceneEntry::simulation, &SceneEntry::set_simulation)
        .property("assets", &SceneEntry::assets).meta("editor", false)
        .property("environment", &SceneEntry::environment, &SceneEntry::set_environment)
        .property("has_authored_lighting", &SceneEntry::has_authored_lighting)
        .property("bounds", &SceneEntry::bounds).meta("editor", false)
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
        .reflect("screenshot_state", &SceneEntry::screenshot_state).param("id")
        .method("create_trigger", &SceneEntry::create_trigger).meta("editor", false)
            .param("target").param("radius").param("name", "")
        .method("destroy_trigger", &SceneEntry::destroy_trigger).meta("editor", false).param("trigger")
        .property("sound_count", &SceneEntry::sound_count)
        .method("stop_sound", &SceneEntry::stop_sound).param("sound")
        .method("apply_lighting", &SceneEntry::apply_lighting).meta("editor", false).param("environment").param("lighting")
        .method("play_sound", &SceneEntry::play_sound).param("desc").param("source", 0u)
        .reflect("poll_actor_events", &SceneEntry::poll_actor_events).meta("editor", false)
        .reflect("poll_triggers", &SceneEntry::poll_triggers).meta("editor", false).param("observer")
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
    batch.function("engine.flush", &flush);
    batch.function("texture.import", &import_texture).param("path");
    batch.function("scene.revision", &revision);
    owner = registry.commit(std::move(batch));
    return owner.ok();
}

void uninstall() { owner.reset(); }

}  // namespace Corona::Sdk::SceneReflection
