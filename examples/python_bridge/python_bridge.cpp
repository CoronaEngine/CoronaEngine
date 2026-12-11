// C ABI bridge over the scene SDK.
//
// The SDK is a C++ API: `Engine::instance()`, `Scene`, `Actor`, `Result<T>`. None
// of that is callable from Python's ctypes, which speaks only C. This file
// flattens the SDK onto a small `extern "C"` surface with integer handles, and
// nothing else:
//
//   * every entry returns `uint32_t` (a `Corona::Sdk::Status`) or a handle;
//     handles are 0 on failure, and `ce_last_error()` explains the last failure;
//   * strings answered by the bridge stay valid until the next call on the same
//     thread — copy them immediately if they must outlive that;
//   * transforms cross the boundary as flat float arrays in degrees, because
//     "pitch/yaw/roll in radians" is the kind of thing a dynamic caller gets
//     wrong silently.
//
// Ownership: the bridge owns every scene it created. Actors and cameras are
// addressed by their SDK ids and re-resolved through the owning scene, so a
// stale id reports NotFound instead of dereferencing freed memory.

#include <corona/sdk/corona_sdk.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

#if defined(_WIN32)
#    define CE_API extern "C" __declspec(dllexport)
#else
#    define CE_API extern "C" __attribute__((visibility("default")))
#endif

namespace {

using namespace Corona::Sdk;

constexpr std::uint32_t kAbiVersion = 1;

/// Systems a headless host can assemble without a window or a GPU surface.
constexpr std::uint32_t kSystemsHeadless = kSystemGeometry | kSystemMechanics;

std::mutex g_mutex;
std::unordered_map<std::uint64_t, Scene> g_scenes;
std::uint64_t g_next_scene = 1;
thread_local std::string g_last_error;
thread_local std::string g_text;

void set_error(const std::string& text) {
    g_last_error = text;
}

const char* keep(const std::string& text) {
    g_text = text;
    return g_text.c_str();
}

Scene* find_scene(std::uint64_t handle) {
    const auto it = g_scenes.find(handle);
    return it == g_scenes.end() ? nullptr : &it->second;
}

Status status_of(std::uint32_t raw) {
    return static_cast<Status>(raw);
}

// --- float-array helpers ------------------------------------------------------

bool read3(const float* source, ktm::fvec3& out) {
    if (source == nullptr) return false;
    out = ktm::fvec3{source[0], source[1], source[2]};
    return true;
}

constexpr float kRadToDeg = 57.29577951308232f;
constexpr float kDegToRad = 0.017453292519943295f;

}  // namespace

// ============================================================================
// Diagnostics
// ============================================================================

CE_API std::uint32_t ce_abi_version(void) {
    return kAbiVersion;
}

CE_API const char* ce_status_string(std::uint32_t status) {
    return to_string(status_of(status));
}

CE_API const char* ce_last_error(void) {
    return g_last_error.c_str();
}

/// A short description of what the bridge can do, so a binding can self-check.
CE_API const char* ce_info(void) {
    return keep("corona_python_bridge abi=1 "
                "systems_headless=3 "
                "systems_scene_all=7 "
                "status:0=ok");
}

// ============================================================================
// Lifecycle
// ============================================================================

/// `systems` == 0 means "headless default" (Geometry|Mechanics).
CE_API std::uint32_t ce_initialize(std::uint32_t systems, std::uint32_t tick_rate) {
    std::lock_guard<std::mutex> lock(g_mutex);
    EngineDesc desc{};
    corona_engine_desc_default(&desc);
    desc.systems = systems == 0 ? kSystemsHeadless : systems;
    desc.tick_rate = tick_rate == 0 ? 60 : tick_rate;
    const Status status = Engine::instance().initialize(desc);
    if (status != Status::Ok) {
        set_error(std::string("initialize failed: ") + to_string(status));
    }
    return static_cast<std::uint32_t>(status);
}

CE_API void ce_shutdown(void) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_scenes.clear();
    Engine::instance().shutdown();
}

CE_API std::int32_t ce_initialized(void) {
    return Engine::instance() ? 1 : 0;
}

CE_API void ce_tick(double delta_seconds) {
    Engine::instance().tick(delta_seconds > 0.0 ? delta_seconds : 0.0);
}

CE_API std::uint32_t ce_flush(void) {
    return static_cast<std::uint32_t>(Engine::instance().flush());
}

CE_API std::int32_t ce_should_exit(void) {
    return Engine::instance().should_exit() ? 1 : 0;
}

// ============================================================================
// Scenes
// ============================================================================

CE_API std::uint64_t ce_scene_create(const char* name) {
    std::lock_guard<std::mutex> lock(g_mutex);
    SceneDesc desc{};
    corona_scene_desc_default(&desc);
    if (name != nullptr) desc.name = name;

    Result<Scene> created = Engine::instance().create_scene(desc);
    if (!created) {
        set_error(std::string("create_scene failed: ") + to_string(created.status()));
        return 0;
    }
    const std::uint64_t handle = g_next_scene++;
    g_scenes.emplace(handle, std::move(created).value());
    return handle;
}

CE_API std::uint32_t ce_scene_destroy(std::uint64_t scene) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto it = g_scenes.find(scene);
    if (it == g_scenes.end()) {
        set_error("scene handle not found");
        return static_cast<std::uint32_t>(Status::NotFound);
    }
    const Status status = Engine::instance().destroy_scene(it->second);
    g_scenes.erase(it);
    return static_cast<std::uint32_t>(status);
}

CE_API std::int32_t ce_scene_actor_count(std::uint64_t scene) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const Scene* found = find_scene(scene);
    if (found == nullptr) return -1;
    return static_cast<std::int32_t>(found->actor_count());
}

CE_API const char* ce_scene_name(std::uint64_t scene) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const Scene* found = find_scene(scene);
    if (found == nullptr) return keep("");
    return keep(found->name());
}

// ============================================================================
// Actors
// ============================================================================

/// `pos`/`rot_deg`/`scale` may each be null to keep the descriptor default.
CE_API std::uint64_t ce_actor_create(std::uint64_t scene, const char* name,
                                     const float* pos, const float* rot_deg,
                                     const float* scale) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr) {
        set_error("scene handle not found");
        return 0;
    }
    ActorDesc desc{};
    corona_actor_desc_default(&desc);
    if (name != nullptr) desc.name = name;
    read3(pos, desc.transform.position);
    if (const float* r = rot_deg; r != nullptr) {
        desc.transform.rotation = EulerRadians{r[0] * kDegToRad, r[1] * kDegToRad, r[2] * kDegToRad};
    }
    read3(scale, desc.transform.scale);

    Result<Actor> created = found->create_actor(desc);
    if (!created) {
        set_error(std::string("create_actor failed: ") + to_string(created.status()));
        return 0;
    }
    Actor actor = created.value();
    // `Scene::create_actor` does not carry `desc.transform` into the entity record, so
    // the placement is applied explicitly; reads would otherwise answer the identity
    // transform until the caller wrote one.
    if (pos != nullptr || rot_deg != nullptr || scale != nullptr) {
        actor.set_transform(desc.transform);
    }
    return actor.id().bits;
}

CE_API std::uint32_t ce_actor_destroy(std::uint64_t scene, std::uint64_t actor) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr) return static_cast<std::uint32_t>(Status::NotFound);
    // Actor has no public id constructor: resolve the proxy through the owning scene first.
    Actor target = found->actor(ActorId{actor});
    if (!target) return static_cast<std::uint32_t>(Status::NotFound);
    return static_cast<std::uint32_t>(found->destroy_actor(target));
}

/// Null components are left unchanged; this mirrors the SDK's patch semantics.
CE_API std::uint32_t ce_actor_set_transform(std::uint64_t scene, std::uint64_t actor,
                                            const float* pos, const float* rot_deg,
                                            const float* scale) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr) return static_cast<std::uint32_t>(Status::NotFound);

    Actor target = found->actor(ActorId{actor});
    if (!target) {
        set_error("actor id not found in scene");
        return static_cast<std::uint32_t>(Status::NotFound);
    }
    Transform transform = target.transform();
    read3(pos, transform.position);
    if (const float* r = rot_deg; r != nullptr) {
        transform.rotation = EulerRadians{r[0] * kDegToRad, r[1] * kDegToRad, r[2] * kDegToRad};
    }
    read3(scale, transform.scale);
    return static_cast<std::uint32_t>(target.set_transform(transform));
}

/// Writes 9 floats: position[3], euler degrees[3], scale[3].
CE_API std::uint32_t ce_actor_get_transform(std::uint64_t scene, std::uint64_t actor,
                                            float* out9) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr || out9 == nullptr) return static_cast<std::uint32_t>(Status::InvalidArgument);
    Actor target = found->actor(ActorId{actor});
    if (!target) return static_cast<std::uint32_t>(Status::NotFound);

    const Transform transform = target.transform();
    out9[0] = transform.position.x;
    out9[1] = transform.position.y;
    out9[2] = transform.position.z;
    out9[3] = transform.rotation.pitch * kRadToDeg;
    out9[4] = transform.rotation.yaw * kRadToDeg;
    out9[5] = transform.rotation.roll * kRadToDeg;
    out9[6] = transform.scale.x;
    out9[7] = transform.scale.y;
    out9[8] = transform.scale.z;
    return static_cast<std::uint32_t>(Status::Ok);
}

CE_API std::uint32_t ce_actor_set_visible(std::uint64_t scene, std::uint64_t actor,
                                          std::int32_t visible) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr) return static_cast<std::uint32_t>(Status::NotFound);
    Actor target = found->actor(ActorId{actor});
    if (!target) return static_cast<std::uint32_t>(Status::NotFound);
    return static_cast<std::uint32_t>(target.set_visible(visible != 0));
}

CE_API std::int32_t ce_actor_visible(std::uint64_t scene, std::uint64_t actor) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr) return -1;
    Actor target = found->actor(ActorId{actor});
    if (!target) return -1;
    return target.visible() ? 1 : 0;
}

CE_API const char* ce_actor_name(std::uint64_t scene, std::uint64_t actor) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr) return keep("");
    Actor target = found->actor(ActorId{actor});
    if (!target) return keep("");
    return keep(target.name());
}

CE_API const char* ce_actor_guid(std::uint64_t scene, std::uint64_t actor) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr) return keep("");
    Actor target = found->actor(ActorId{actor});
    if (!target) return keep("");
    return keep(target.guid());
}

/// `AssetState`: 0 queued, 1 loading, 2 ready, 3 failed, -1 unknown.
CE_API std::int32_t ce_actor_asset_state(std::uint64_t scene, std::uint64_t actor) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr) return -1;
    Actor target = found->actor(ActorId{actor});
    if (!target) return -1;
    return static_cast<std::int32_t>(target.asset_state());
}

CE_API std::uint32_t ce_actor_set_name(std::uint64_t scene, std::uint64_t actor,
                                       const char* name) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr || name == nullptr) return static_cast<std::uint32_t>(Status::InvalidArgument);
    Actor target = found->actor(ActorId{actor});
    if (!target) return static_cast<std::uint32_t>(Status::NotFound);
    return static_cast<std::uint32_t>(target.set_name(name));
}

// ============================================================================
// Models
// ============================================================================

CE_API std::uint64_t ce_model_import(std::uint64_t scene, const char* path) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr || path == nullptr) {
        set_error("model_import: bad scene handle or path");
        return 0;
    }
    Result<ModelId> imported = found->import_model(path, GeometryDesc{});
    if (!imported) {
        set_error(std::string("import_model failed: ") + to_string(imported.status()));
        return 0;
    }
    return imported.value().bits;
}

/// `AssetState` of a model: 0 queued, 1 loading, 2 ready, 3 failed, -1 unknown.
CE_API std::int32_t ce_model_state(std::uint64_t scene, std::uint64_t model) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr) return -1;
    return static_cast<std::int32_t>(found->model_state(ModelId{model}));
}

/// Creates an actor that renders an already imported model (no second import).
CE_API std::uint64_t ce_actor_create_with_model(std::uint64_t scene, const char* name,
                                                std::uint64_t model,
                                                const float* pos, const float* rot_deg,
                                                const float* scale) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr) {
        set_error("scene handle not found");
        return 0;
    }
    ActorDesc desc{};
    corona_actor_desc_default(&desc);
    if (name != nullptr) desc.name = name;
    GeometryDesc geometry{};
    corona_geometry_desc_default(&geometry);
    geometry.model_id = model;
    desc.geometry = geometry;
    read3(pos, desc.transform.position);
    if (const float* r = rot_deg; r != nullptr) {
        desc.transform.rotation = EulerRadians{r[0] * kDegToRad, r[1] * kDegToRad, r[2] * kDegToRad};
    }
    read3(scale, desc.transform.scale);

    Result<Actor> created = found->create_actor(desc);
    if (!created) {
        set_error(std::string("create_actor failed: ") + to_string(created.status()));
        return 0;
    }
    Actor actor = created.value();
    // `Scene::create_actor` does not carry `desc.transform` into the entity record, so
    // the placement is applied explicitly; reads would otherwise answer the identity
    // transform until the caller wrote one.
    if (pos != nullptr || rot_deg != nullptr || scale != nullptr) {
        actor.set_transform(desc.transform);
    }
    return actor.id().bits;
}

// ============================================================================
// Cameras
// ============================================================================

CE_API std::uint64_t ce_camera_create(std::uint64_t scene) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr) {
        set_error("scene handle not found");
        return 0;
    }
    CameraDesc desc{};
    corona_camera_desc_default(&desc);
    Result<Camera> created = found->create_camera(desc);
    if (!created) {
        set_error(std::string("create_camera failed: ") + to_string(created.status()));
        return 0;
    }
    return created.value().id().bits;
}

CE_API std::uint32_t ce_camera_destroy(std::uint64_t scene, std::uint64_t camera) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr) return static_cast<std::uint32_t>(Status::NotFound);
    Camera target = found->camera(CameraId{camera});
    if (!target) return static_cast<std::uint32_t>(Status::NotFound);
    return static_cast<std::uint32_t>(found->destroy_camera(target));
}

/// `fov` <= 0 keeps the current field of view; null vectors keep the current value.
CE_API std::uint32_t ce_camera_set_pose(std::uint64_t scene, std::uint64_t camera,
                                        const float* pos, const float* forward,
                                        float fov) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr) return static_cast<std::uint32_t>(Status::NotFound);
    Camera target = found->camera(CameraId{camera});
    if (!target) return static_cast<std::uint32_t>(Status::NotFound);

    Pose pose = target.pose();
    read3(pos, pose.position);
    read3(forward, pose.forward);
    if (fov > 0.0f) pose.fov = fov;
    return static_cast<std::uint32_t>(target.set_pose(pose));
}

/// Writes 7 floats: position[3], forward[3], fov.
CE_API std::uint32_t ce_camera_get_pose(std::uint64_t scene, std::uint64_t camera,
                                        float* out7) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr || out7 == nullptr) return static_cast<std::uint32_t>(Status::InvalidArgument);
    Camera target = found->camera(CameraId{camera});
    if (!target) return static_cast<std::uint32_t>(Status::NotFound);
    const Pose pose = target.pose();
    out7[0] = pose.position.x;
    out7[1] = pose.position.y;
    out7[2] = pose.position.z;
    out7[3] = pose.forward.x;
    out7[4] = pose.forward.y;
    out7[5] = pose.forward.z;
    out7[6] = pose.fov;
    return static_cast<std::uint32_t>(Status::Ok);
}

CE_API std::uint32_t ce_scene_set_active_camera(std::uint64_t scene, std::uint64_t camera) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr) return static_cast<std::uint32_t>(Status::NotFound);
    Camera target = found->camera(CameraId{camera});
    if (!target) return static_cast<std::uint32_t>(Status::NotFound);
    return static_cast<std::uint32_t>(found->set_active_camera(target));
}

// ============================================================================
// Scene-level state
// ============================================================================

CE_API std::uint32_t ce_scene_set_enabled(std::uint64_t scene, std::int32_t enabled) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr) return static_cast<std::uint32_t>(Status::NotFound);
    return static_cast<std::uint32_t>(found->set_enabled(enabled != 0));
}

CE_API std::int32_t ce_scene_enabled(std::uint64_t scene) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const Scene* found = find_scene(scene);
    if (found == nullptr) return -1;
    return found->enabled() ? 1 : 0;
}

CE_API std::uint32_t ce_scene_set_simulation_enabled(std::uint64_t scene, std::int32_t enabled) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr) return static_cast<std::uint32_t>(Status::NotFound);
    return static_cast<std::uint32_t>(found->set_simulation_enabled(enabled != 0));
}

/// Writes 6 floats: world AABB min[3], max[3].
CE_API std::uint32_t ce_scene_bounds(std::uint64_t scene, float* out6) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr || out6 == nullptr) return static_cast<std::uint32_t>(Status::InvalidArgument);
    const Aabb bounds = found->bounds();
    out6[0] = bounds.min.x;
    out6[1] = bounds.min.y;
    out6[2] = bounds.min.z;
    out6[3] = bounds.max.x;
    out6[4] = bounds.max.y;
    out6[5] = bounds.max.z;
    return static_cast<std::uint32_t>(Status::Ok);
}

/// Writes 3 ints: ready, loading, failed.
CE_API std::uint32_t ce_scene_assets(std::uint64_t scene, std::int32_t* out3) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Scene* found = find_scene(scene);
    if (found == nullptr || out3 == nullptr) return static_cast<std::uint32_t>(Status::InvalidArgument);
    const AssetSummary summary = found->assets();
    out3[0] = static_cast<std::int32_t>(summary.ready);
    out3[1] = static_cast<std::int32_t>(summary.loading);
    out3[2] = static_cast<std::int32_t>(summary.failed);
    return static_cast<std::uint32_t>(Status::Ok);
}
