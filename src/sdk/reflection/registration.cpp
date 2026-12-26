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
        .property<&ModelEntry::state>()
        .reflect<&ModelEntry::release>();

    batch.object_type<ActorEntry>("Actor", [](const ActorEntry& item) {
        return scene_alive(item.scene) && item.actor;
    })
        .property("id", &ActorEntry::identity)
        .property<&ActorEntry::guid>()
        .property<&ActorEntry::name, &ActorEntry::rename>()
        .property<&ActorEntry::visible, &ActorEntry::show>()
        .property<&ActorEntry::position, &ActorEntry::move>()
        .property<&ActorEntry::rotation, &ActorEntry::set_rotation>()
        .property<&ActorEntry::transform, &ActorEntry::set_transform>()
        .property<&ActorEntry::model_path>().meta("editor", false)
        .property<&ActorEntry::bounds>()
        .property<&ActorEntry::asset_state>()
        .property<&ActorEntry::animation>()
        .property<&ActorEntry::mechanics, &ActorEntry::set_mechanics>()
        .property<&ActorEntry::move_state>()
        .property<&ActorEntry::has_body>()
        .property<&ActorEntry::materials, &ActorEntry::set_materials>()
        .property<&ActorEntry::material_count>().meta("editor", false)
        .reflect<&ActorEntry::set_foot_plant>()
            .param("bone").param("chain_length", 3).param("damping", 0.88).param("weight_decay", 0.8)
        .reflect<&ActorEntry::clear_foot_plant>().param("bone")
        .method("move", &ActorEntry::submit_move).param("input")
        .reflect<&ActorEntry::set_matrix>().meta("editor", false).param("matrix")
        .reflect<&ActorEntry::play_animation>().param("clip").param("blend_seconds", 0.2)
        .reflect<&ActorEntry::pause_animation>().param("paused")
        .reflect<&ActorEntry::stop_animation>()
        .reflect<&ActorEntry::set_animation_speed>().param("speed")
        .reflect<&ActorEntry::set_animation_loop>().param("loop")
        .reflect<&ActorEntry::material>().meta("editor", false).param("index")
        .reflect<&ActorEntry::set_material>().meta("editor", false).param("material")
        .reflect<&ActorEntry::destroy>();

    batch.object_type<CameraEntry>("Camera", [](const CameraEntry& item) {
        return scene_alive(item.scene) && item.camera;
    })
        .property("id", &CameraEntry::identity)
        .property<&CameraEntry::active>()
        .property<&CameraEntry::pose, &CameraEntry::set_pose>()
        .property<&CameraEntry::view, &CameraEntry::set_view>()
        .property<&CameraEntry::projection, &CameraEntry::set_projection>()
        .property<&CameraEntry::vision, &CameraEntry::set_vision>()
        .property<&CameraEntry::position, &CameraEntry::move>().meta("editor", false)
        .property<&CameraEntry::fov, &CameraEntry::set_fov>().meta("editor", false).meta("unit", "degrees")
        .reflect<&CameraEntry::apply_vision>().meta("editor", false).param("settings").param("overrides")
        .reflect<&CameraEntry::activate>()
        .reflect<&CameraEntry::destroy>();

    batch.object_type<SceneEntry>("Scene", [](const SceneEntry& item) {
        return static_cast<bool>(item.scene);
    })
        .property("id", &SceneEntry::identity)
        .property<&SceneEntry::name, &SceneEntry::rename>()
        .property<&SceneEntry::enabled, &SceneEntry::set_enabled>()
        .property("simulation_enabled", &SceneEntry::simulation, &SceneEntry::set_simulation)
        .property<&SceneEntry::assets>().meta("editor", false)
        .property<&SceneEntry::environment, &SceneEntry::set_environment>()
        .property<&SceneEntry::has_authored_lighting>()
        .property<&SceneEntry::bounds>().meta("editor", false)
        .property<&SceneEntry::models>()
        .property<&SceneEntry::actors>()
        .property<&SceneEntry::cameras>()
        .property<&SceneEntry::active_camera>()
        .property<&SceneEntry::actor_count>()
        .property<&SceneEntry::camera_count>()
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
        .reflect<&SceneEntry::stop_sound>().param("sound")
        .reflect<&SceneEntry::apply_lighting>().meta("editor", false).param("environment").param("lighting")
        .reflect<&SceneEntry::play_sound>().param("desc").param("source", 0u)
        .reflect<&SceneEntry::poll_actor_events>().meta("editor", false)
        .reflect<&SceneEntry::poll_triggers>().meta("editor", false).param("observer")
        .reflect<&SceneEntry::create_actor>().param("name", "").param("guid", "")
            .param("desc", make_desc<ActorDesc>())
        .reflect<&SceneEntry::actor_by_id>().param("id")
        .reflect<&SceneEntry::actor_by_guid>().param("guid")
        .reflect<&SceneEntry::create_camera>().param("desc", make_desc<CameraDesc>())
        .reflect<&SceneEntry::destroy>();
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
