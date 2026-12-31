#pragma once

#include <CoronaEngine.h>
#include <services/reflection/value.h>

#include <cmath>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace Corona::Sdk::SceneReflection {
struct ActorEventState {
    bool asset_ready{false};
    bool animation_finished{false};
};

inline float component(const double& v) {
    if (!std::isfinite(v) || std::abs(v) > (std::numeric_limits<float>::max)())
        throw std::invalid_argument("component outside float range");
    return static_cast<float>(v);
}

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

struct ModelEntry;

// The SDK owns each object. All languages refer to the same entry,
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
    void set_foot_plant(const std::string& bone, int chain_length, double damping, double weight_decay);
    void clear_foot_plant(const std::string& bone);
    void submit_move(const MoveInput&);
    MoveState move_state() const { return actor.move_state(); }
    void set_rotation(Rotation);
    uint32_t material_count() const { return actor.material_count(); }
    std::vector<MaterialOverride> materials() const { return actor.material_overrides(); }
    MaterialOverride material(uint32_t index) const;
    void set_material(const MaterialOverride&);
    void set_materials(const std::vector<MaterialOverride>&);
    void set_name(const std::string&);
    void set_visible(bool);
    void set_position(Vec3);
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
    Reflection::Data vision_parameters() const;
    bool active() const;
    void set_pose(const Pose&);
    void set_view(const View&);
    void set_projection(const Projection&);
    void set_vision(const VisionSettings&);
    void apply_vision(const VisionSettings&, const Reflection::Data& overrides);
    void set_fov(double);
    void set_position(Vec3);
    void activate();
    void destroy();
};

struct SceneEntry {
    uint32_t id;
    Scene scene;

    uint32_t identity() const { return id; }
    std::string name() const { return scene.name(); }
    bool enabled() const { return scene.enabled(); }
    bool simulation_enabled() const { return scene.simulation_enabled(); }
    uint64_t actor_count() const { return scene.actor_count(); }
    uint64_t camera_count() const { return scene.camera_count(); }
    Aabb bounds() const { return scene.bounds(); }
    AssetSummary assets() const { return scene.assets(); }
    EnvironmentState environment() const { return scene.environment(); }
    bool has_authored_lighting() const { return scene.has_authored_lighting(); }
    void set_environment(const EnvironmentState&);
    void apply_lighting(const EnvironmentState&, const Reflection::Data& lighting);
    uint64_t request_screenshot(const std::string& path, uint32_t camera, uint32_t render_frames,
                                uint32_t warmup_frames, const std::string& timings_path);
    ScreenshotState screenshot_state(uint64_t) const;
    std::optional<std::weak_ptr<CameraEntry>> camera_by_id(uint32_t camera) const;
    TriggerId create_trigger(uint32_t target, double radius, const std::string& name);
    void destroy_trigger(TriggerId trigger);
    uint64_t sound_count() const { return scene.sound_count(); }
    void stop_sound(uint64_t sound);
    uint64_t play_sound(SoundDesc sound, uint32_t source);
    std::vector<TriggerEvent> poll_triggers(uint32_t);
    SceneChanges changes_since(uint64_t sequence) const { return scene.changes_since(sequence); }
    std::vector<ActorEvent> poll_actor_events() const;
    std::vector<std::weak_ptr<ModelEntry>> models() const;
    std::optional<std::weak_ptr<ModelEntry>> find_model(uint32_t) const;
    std::weak_ptr<ModelEntry> import_model(const std::string&, double, uint32_t);
    void set_name(const std::string&);
    void set_enabled(bool);
    void set_simulation_enabled(bool);
    std::weak_ptr<ActorEntry> create_actor(const std::string&, const std::string&, ActorDesc);
    std::vector<std::weak_ptr<ActorEntry>> create_actors(std::vector<ActorDesc> descriptions);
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
    bool alive() const;
    AssetState state() const;
    void release();
};

EngineState engine_state();
void request_exit();
void flush();
std::uint64_t import_texture(const std::string& path);
uint64_t revision();
bool scene_alive(uint32_t id);
std::weak_ptr<SceneEntry> get_scene(int64_t id);
std::weak_ptr<SceneEntry> create_scene(const std::string& name);
std::vector<std::weak_ptr<SceneEntry>> scenes();

}  // namespace Corona::Sdk::SceneReflection
