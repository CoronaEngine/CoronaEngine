#pragma once

#ifndef CORONA_ENGINE_C_H
#define CORONA_ENGINE_C_H

/*
 * CoronaEngine scene SDK - stable C ABI.
 *
 * This header is pure C. It never includes a C++ or engine-internal header.
 * The C ABI wraps the tree-internal C++ scene SDK (src/sdk/CoronaEngine.h); objects are addressed by opaque
 * 64-bit handles, operations return ce_status, and values are written through
 * output parameters.
 *
 * Strings are UTF-8, NUL-terminated, and required to be non-null on input.
 * Input strings and arrays are borrowed only for the duration of the call.
 * Output strings use a caller-provided buffer:
 *
 *     size_t size = 0;
 *     ce_status status = ce_scene_name(scene, NULL, &size);
 *     // status == CE_BUFFER_TOO_SMALL and size is the required byte count
 *     // (including the terminator); call again with a buffer of that size.
 *
 * A null buffer or a buffer smaller than the required size returns
 * CE_BUFFER_TOO_SMALL and writes the required size through inout_size.
 *
 * Handles are session-local, are not pointers, and are invalidated by their
 * owning object's destruction. A zero handle is invalid. Actor, camera, model,
 * sound, screenshot, and trigger handles are also bound to their owning scene:
 * passing one with another scene returns CE_NOT_FOUND. Trigger-event snapshots
 * are the exception: they are created by ce_scene_poll_triggers, are not
 * scene-bound, and stay valid until ce_trigger_events_release() or
 * ce_shutdown(), whichever comes first. A release is consuming; releasing the
 * same snapshot twice returns CE_NOT_FOUND. Handle values must not be persisted
 * or passed between processes. The engine is a process singleton:
 *
 * initialize it once, tick it from the host, shut it down after all other calls
 * have stopped, and do not reinitialize it in the same process. The scene SDK
 * accepts only scene systems; requesting UI, script, or network systems is
 * rejected by the runtime.
 *
 * Threading follows the C++ SDK: initialization and shutdown are host-thread
 * operations; tick is called by the host on one thread at a time; scene,
 * actor, and camera reads may run on other threads and writes take effect at a
 * later tick. ce_shutdown must not race with any other call. Each diagnostic is
 * per calling thread.
 *
 * ce_last_error() is diagnostic text for the calling thread. It is cleared at
 * the start of every status-returning call and set on failure. Async results
 * carry their own state and must not rely on the thread-local error text.
 *
 * Descriptor contract:
 *   - Descriptors start with ce_header {size, version}. Initialize them with the
 *     matching ce_*_default(desc, size) before changing fields. The default
 *     function writes only the declared size and sets header.size to that
 *     written byte count; header.version is CE_STRUCT_VERSION.
 *   - A function reads only fields covered by header.size. An older/smaller
 *     descriptor remains valid; appended fields are ignored. A descriptor larger
 *     than the library knows keeps its trailing bytes untouched.
 *   - header.version == 0 is invalid; a version newer than CE_STRUCT_VERSION is
 *     rejected with CE_UNSUPPORTED.
 *   - Input strings and pointer arrays are borrowed for the duration of the call
 *     only. The library copies what it needs before returning.
 *   - Material and appearance data appended after the Phase 2A actor shape are
 *     ignored by older libraries and cannot be read back through this header;
 *     consumers that need cross-version readback should query the returned SDK
 *     state.
 *
 * Semantics worth calling out:
 *   - ce_engine_scene_count()/ce_engine_scene_at() enumerate the engine's live
 *     scene list, including scenes created outside this ABI. A scene handle is a
 *     stable token while that scene is alive; if the engine destroys the scene,
 *     the handle becomes invalid and subsequent calls return CE_NOT_FOUND. The C
 *     ABI does not own or create scene objects itself.
 *   - ce_actor_material_count()/indices describe stored MaterialOverride rows,
 *     not mesh material slots. ce_actor_material_get() returns an expanded
 *     MaterialState; the name is queried separately.
 *   - ce_actor_material_override_get() sets out->name to NULL and fills only
 *     scalar/optional fields. Query the name with
 *     ce_actor_material_override_name() before passing that row back to
 *     ce_actor_set_material_overrides(); setters require a non-null name.
 *   - ce_actor_play_animation() returns CE_NOT_READY while the player has no
 *     ready clip; animation_state and load_status report "none"/"loading"/
 *     "ready"/"error" without blocking.
 *   - ce_vision_settings values are a closed set: render_mode is one of
 *     path_tracing, restir, ssat, progressive_path_tracing, svgf; denoiser is
 *     one of scene, svgf, reblur, relax. Invalid values return
 *     CE_INVALID_ARGUMENT.
 *   - ce_scene_set_environment_with_lighting() with an empty string preserves
 *     the scene's current authored lighting; it does not clear it.
 *   - ce_screenshot_desc.timings_path must be a non-null string ("" disables
 *     timings). A screenshot handle lives until its scene is destroyed or the
 *     engine is shut down; there is no separate screenshot-release function.
 *   - ce_trigger_event.id is the SDK trigger id reported by poll_triggers; it is
 *     not a ce_trigger handle and must not be passed to ce_scene_destroy_trigger().
 *   - ce_actor_desc.materials/appearance are copied at actor creation. An older
 *     library that does not know those fields ignores them silently; this ABI
 *     has no way to report that the fields were not consumed.
 *
 * The full reference and the mapping from the C++ scene SDK methods to C ABI
 * functions (including explicit N/A entries) is shipped with the shared package
 * as share/doc/corona-sdk/c-abi-reference.md; it is also in the source tree at
 * docs/c-abi-reference.md.
 */

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#    if defined(CE_API_BUILD)
#        define CE_API __declspec(dllexport)
#    elif defined(CE_SHARED)
#        define CE_API __declspec(dllimport)
#    else
#        define CE_API
#    endif
#    define CE_CALL __cdecl
#else
#    if defined(CE_API_BUILD)
#        define CE_API __attribute__((visibility("default")))
#    elif defined(CE_SHARED)
#        define CE_API __attribute__((visibility("default")))
#    else
#        define CE_API
#    endif
#    define CE_CALL
#endif

#if defined(_WIN32)
#    define CP_CALL __cdecl
#    define CP_PLUGIN_EXPORT __declspec(dllexport)
#else
#    define CP_CALL
#    define CP_PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define CE_ABI_VERSION 1u
#define CE_STRUCT_VERSION 1u

typedef uint32_t ce_status;
enum {
    CE_OK = 0,
    CE_INVALID_ARGUMENT = 1,
    CE_WRONG_THREAD = 2,
    CE_STALE_HANDLE = 3,
    CE_NOT_FOUND = 4,
    CE_UNSUPPORTED = 5,
    CE_IO_ERROR = 6,
    CE_OUT_OF_MEMORY = 7,
    CE_SHUTTING_DOWN = 8,
    CE_INTERNAL = 9,
    CE_NOT_READY = 10,
    CE_BUFFER_TOO_SMALL = 11
};

typedef struct ce_header {
    uint32_t size;
    uint32_t version;
} ce_header;

typedef struct ce_scene { uint64_t bits; } ce_scene;
typedef struct ce_actor { uint64_t bits; } ce_actor;
typedef struct ce_camera { uint64_t bits; } ce_camera;
typedef struct ce_model { uint64_t bits; } ce_model;
typedef struct ce_sound { uint64_t bits; } ce_sound;
typedef struct ce_screenshot { uint64_t bits; } ce_screenshot;
typedef struct ce_trigger { uint64_t bits; } ce_trigger;
typedef struct ce_trigger_events { uint64_t bits; } ce_trigger_events;

typedef struct ce_vec3 {
    float x, y, z;
} ce_vec3;

/* Euler angles in radians, applied X then Y then Z (qz * qy * qx). */
typedef struct ce_euler_radians {
    float pitch, yaw, roll;
} ce_euler_radians;

typedef struct ce_transform {
    ce_vec3 position;
    ce_euler_radians rotation;
    ce_vec3 scale;
} ce_transform;

typedef struct ce_aabb {
    ce_vec3 min;
    ce_vec3 max;
} ce_aabb;

typedef struct ce_pose {
    ce_vec3 position;
    ce_vec3 forward;
    ce_vec3 world_up;
    float fov;
} ce_pose;

typedef struct ce_view {
    uint8_t open;
    int32_t width;
    int32_t height;
} ce_view;

typedef struct ce_projection {
    float near_plane;
    float far_plane;
    uint8_t mirrored;
} ce_projection;

/* Column-major 4x4 matrix: m[column * 4 + row], matching ktm::fmat4x4. */
typedef struct ce_mat4 {
    float m[16];
} ce_mat4;

/* Closed value sets: render_mode = path_tracing | restir | ssat |
 * progressive_path_tracing | svgf; denoiser = scene | svgf | reblur | relax.
 * Strings are borrowed for the call. */
typedef struct ce_vision_settings {
    const char* render_mode; /* borrowed for the call */
    const char* denoiser;
    uint8_t denoise;
} ce_vision_settings;

#define CE_SYSTEM_GEOMETRY  (1u << 0)
#define CE_SYSTEM_MECHANICS (1u << 1)
#define CE_SYSTEM_OPTICS    (1u << 2)
#define CE_SYSTEM_DISPLAY   (1u << 3)
#define CE_SYSTEM_ACOUSTICS (1u << 4)
#define CE_SYSTEM_SCRIPT    (1u << 5)
#define CE_SYSTEM_NETWORK   (1u << 6)
#define CE_SYSTEM_UI        (1u << 7)
#define CE_SYSTEMS_SCENE \
    (CE_SYSTEM_GEOMETRY | CE_SYSTEM_MECHANICS | CE_SYSTEM_OPTICS | CE_SYSTEM_ACOUSTICS)

typedef uint32_t ce_asset_state;
enum {
    CE_ASSET_QUEUED = 0,
    CE_ASSET_LOADING = 1,
    CE_ASSET_READY = 2,
    CE_ASSET_FAILED = 3
};

typedef struct ce_asset_summary {
    uint32_t ready;
    uint32_t loading;
    uint32_t failed;
} ce_asset_summary;

typedef uint32_t ce_body_type;
enum {
    CE_BODY_STATIC = 0,
    CE_BODY_DYNAMIC = 1,
    CE_BODY_PHANTOM = 2,
    CE_BODY_KINEMATIC = 3
};

typedef struct ce_mechanics_desc {
    ce_header header;
    uint32_t body;
    float mass;
    float restitution;
    float damping;
    uint8_t lock_linear[3];
    uint8_t lock_angular[3];
} ce_mechanics_desc;

typedef struct ce_mechanics_state {
    uint32_t body;
    float mass;
    float restitution;
    float damping;
    uint8_t lock_linear[3];
    uint8_t lock_angular[3];
} ce_mechanics_state;

typedef struct ce_move_input {
    ce_vec3 velocity;
    float dt;
    uint8_t jump;
    uint8_t turn;
    float facing;
} ce_move_input;

typedef struct ce_move_state {
    uint8_t valid;
    uint8_t in_flight;
    ce_status status;
    ce_vec3 position;
    ce_vec3 normal;
    ce_vec3 rotation;
    uint8_t grounded;
    uint8_t ceiling;
    uint8_t collided;
} ce_move_state;

typedef struct ce_environment_desc {
    ce_header header;
    ce_vec3 sun_direction;
    float sun_intensity;
    float sky_intensity;
    ce_vec3 gravity;
    float floor_y;
    float floor_restitution;
    float fixed_dt;
} ce_environment_desc;

typedef struct ce_color4 {
    float r, g, b, a;
} ce_color4;

typedef struct ce_material_texture {
    const char* path;
    const char* encoding;
    uint8_t has_resource_id;
    uint64_t resource_id;
    float uv[9]; /* row-major affine UV transform */
    const char* wrap;
    const char* filter;
} ce_material_texture;

typedef struct ce_material_slot {
    uint8_t has_constant;
    ce_vec3 constant;
    uint8_t has_texture;
    ce_material_texture texture;
    uint8_t texture_sqrt;
} ce_material_slot;

typedef struct ce_principled_desc {
    const char* material;
    uint8_t has_index;
    uint32_t index;
    ce_material_slot base_color;
    ce_material_slot roughness;
    ce_material_slot metallic;
    ce_material_slot transmission;
    ce_material_slot coat;
    ce_material_slot coat_roughness;
    uint8_t has_normal;
    ce_material_texture normal;
    uint8_t has_emission;
    ce_material_slot emission;
    uint8_t two_sided;
} ce_principled_desc;

typedef struct ce_material_override {
    const char* name;
    uint8_t has_index;
    uint32_t index;
    uint8_t has_base_color;
    ce_color4 base_color;
    uint8_t has_emissive;
    ce_vec3 emissive;
    uint8_t has_specular_color;
    ce_vec3 specular_color;
    uint8_t has_metallic;
    float metallic;
    uint8_t has_roughness;
    float roughness;
    uint8_t has_ior;
    float ior;
    uint8_t has_specular_factor;
    float specular_factor;
    uint8_t has_normal_scale;
    float normal_scale;
    uint8_t has_occlusion_strength;
    float occlusion_strength;
    uint8_t has_clearcoat;
    float clearcoat;
    uint8_t has_clearcoat_roughness;
    float clearcoat_roughness;
    uint8_t has_transmission;
    float transmission;
    uint8_t has_anisotropic;
    float anisotropic;
    uint8_t has_unlit;
    uint8_t unlit;
    uint8_t has_double_sided;
    uint8_t double_sided;
} ce_material_override;

typedef struct ce_material_state {
    ce_color4 base_color;
    ce_vec3 emissive;
    ce_vec3 specular_color;
    float metallic;
    float roughness;
    float ior;
    float specular_factor;
    float normal_scale;
    float occlusion_strength;
    float clearcoat;
    float clearcoat_roughness;
    float transmission;
    float anisotropic;
    uint8_t unlit;
    uint8_t double_sided;
} ce_material_state;

typedef struct ce_animation_state {
    uint32_t clip_count;
    double time_seconds;
    float transition_weight;
    double speed_scale;
    uint8_t paused;
    uint8_t loop;
    uint8_t finished;
} ce_animation_state;

typedef struct ce_animation_clip_info {
    double duration_seconds;
} ce_animation_clip_info;

typedef struct ce_trigger_event {
    uint64_t id; /* TriggerId from the SDK, not a ce_trigger handle */
    uint8_t entered;
} ce_trigger_event;

/*
 * Descriptors start with a ce_header. Use the matching ce_*_default function
 * first, passing sizeof(*desc) as size, then overwrite the fields you need.
 * The function writes at most min(size, the library's known structure size),
 * stamps header.size with the number of bytes it actually wrote, and does not
 * preserve values written beforehand.
 *
 * The library validates header.size/header.version on input. A version newer
 * than the library supports is rejected with CE_UNSUPPORTED; a structure
 * smaller than the library's initial shape is rejected with
 * CE_INVALID_ARGUMENT. Larger structures are accepted and fields beyond the
 * library's known shape are ignored. Output structures are written only within
 * the caller's declared size. The size argument to ce_*_default is the
 * caller's buffer capacity; it lets an older caller use the same helper with a
 * newer library without having memory beyond its descriptor overwritten.
 */
typedef struct ce_engine_desc {
    ce_header header;
    uint32_t systems;
    uint32_t tick_rate;
} ce_engine_desc;

typedef struct ce_scene_desc {
    ce_header header;
    const char* name; /* borrowed for the call; "" is valid */
} ce_scene_desc;

typedef struct ce_geometry_desc {
    ce_header header;
    const char* model; /* borrowed for the call; "" means no model path */
    ce_model model_handle; /* C ABI model handle; zero means no reused import */
    uint32_t import_flags;
    float scale;
} ce_geometry_desc;

typedef struct ce_actor_desc {
    ce_header header;
    const char* name;
    const char* guid;
    ce_transform transform;
    uint8_t visible;      /* 0 or 1 */
    uint8_t has_geometry; /* 0 or 1 */
    ce_geometry_desc geometry;
    /* Appended after the Phase 1 shape; older descriptors omit these fields. */
    uint8_t has_mechanics; /* 0 or 1 */
    ce_mechanics_desc mechanics;
    /* Appended after the Phase 2A shape; older descriptors omit these fields. */
    const ce_material_override* materials; /* borrowed for the call */
    size_t material_count;
    uint8_t has_appearance; /* 0 or 1 */
    ce_principled_desc appearance;
} ce_actor_desc;

typedef struct ce_camera_desc {
    ce_header header;
    ce_pose pose;
    ce_view view;
    ce_projection projection;
} ce_camera_desc;

typedef struct ce_sound_desc {
    ce_header header;
    const char* path; /* borrowed for the call; "" is rejected by the SDK */
    float volume;
    uint8_t loop;
    ce_actor source; /* zero = scene sound; otherwise an actor in the same scene */
} ce_sound_desc;

typedef struct ce_screenshot_desc {
    ce_header header;
    const char* path; /* borrowed for the call; "" is rejected */
    ce_camera camera; /* zero = active camera; otherwise a camera in the same scene */
    uint32_t render_frames;
    uint32_t warmup_frames;
    const char* timings_path; /* required, non-null; "" disables timings */
} ce_screenshot_desc;

typedef struct ce_screenshot_state {
    uint8_t done;
    uint8_t ok;
    ce_status status;
} ce_screenshot_state;

CE_API uint32_t ce_abi_version(void);
CE_API const char* ce_status_string(ce_status status);
CE_API const char* ce_last_error(void);

CE_API void ce_engine_desc_default(ce_engine_desc* desc, size_t size);
CE_API void ce_scene_desc_default(ce_scene_desc* desc, size_t size);
CE_API void ce_geometry_desc_default(ce_geometry_desc* desc, size_t size);
CE_API void ce_actor_desc_default(ce_actor_desc* desc, size_t size);
CE_API void ce_camera_desc_default(ce_camera_desc* desc, size_t size);
CE_API void ce_mechanics_desc_default(ce_mechanics_desc* desc, size_t size);
CE_API void ce_mechanics_state_default(ce_mechanics_state* state);
CE_API void ce_move_input_default(ce_move_input* input);
CE_API void ce_environment_desc_default(ce_environment_desc* desc, size_t size);
CE_API void ce_mat4_identity(ce_mat4* matrix);
CE_API void ce_vision_settings_default(ce_vision_settings* settings);
CE_API void ce_sound_desc_default(ce_sound_desc* desc, size_t size);
CE_API void ce_screenshot_desc_default(ce_screenshot_desc* desc, size_t size);
CE_API void ce_material_texture_default(ce_material_texture* texture);
CE_API void ce_material_slot_default(ce_material_slot* slot);
CE_API void ce_principled_desc_default(ce_principled_desc* desc);
CE_API void ce_material_override_default(ce_material_override* desc);

CE_API ce_status ce_initialize(const ce_engine_desc* desc);
CE_API ce_status ce_shutdown(void);
CE_API uint8_t ce_initialized(void);
CE_API ce_status ce_tick(double delta_seconds);
CE_API ce_status ce_flush(void);
CE_API void ce_request_exit(void);
CE_API uint8_t ce_should_exit(void);

CE_API ce_status ce_engine_scene_count(size_t* out_count);
CE_API ce_status ce_engine_scene_at(size_t index, ce_scene* out_scene);

CE_API ce_status ce_scene_create(const ce_scene_desc* desc, ce_scene* out_scene);
CE_API ce_status ce_scene_destroy(ce_scene scene);
CE_API ce_status ce_scene_name(ce_scene scene, char* buffer, size_t* inout_size);
CE_API ce_status ce_scene_set_name(ce_scene scene, const char* name);
CE_API ce_status ce_scene_revision(ce_scene scene, uint64_t* out_revision);
CE_API ce_status ce_scene_actor_count(ce_scene scene, size_t* out_count);
CE_API ce_status ce_scene_actor_at(ce_scene scene, size_t index, ce_actor* out_actor);
CE_API ce_status ce_scene_actor_by_guid(ce_scene scene, const char* guid,
                                        ce_actor* out_actor);
CE_API ce_status ce_scene_camera_count(ce_scene scene, size_t* out_count);
CE_API ce_status ce_scene_camera_at(ce_scene scene, size_t index, ce_camera* out_camera);
CE_API ce_status ce_scene_active_camera(ce_scene scene, ce_camera* out_camera);
CE_API ce_status ce_scene_set_enabled(ce_scene scene, uint8_t enabled);
CE_API ce_status ce_scene_enabled(ce_scene scene, uint8_t* out_enabled);
CE_API ce_status ce_scene_set_simulation_enabled(ce_scene scene, uint8_t enabled);
CE_API ce_status ce_scene_simulation_enabled(ce_scene scene, uint8_t* out_enabled);
CE_API ce_status ce_scene_bounds(ce_scene scene, ce_aabb* out_bounds);
CE_API ce_status ce_scene_assets(ce_scene scene, ce_asset_summary* out_summary);
CE_API ce_status ce_scene_set_environment(ce_scene scene,
                                          const ce_environment_desc* desc);
/* An empty authored_lighting string preserves the current authored lighting. */
CE_API ce_status ce_scene_set_environment_with_lighting(ce_scene scene,
                                                        const ce_environment_desc* desc,
                                                        const char* authored_lighting);
CE_API ce_status ce_scene_get_environment(ce_scene scene, ce_environment_desc* out);
CE_API ce_status ce_scene_play_sound(ce_scene scene, const ce_sound_desc* desc,
                                     ce_sound* out_sound);
CE_API ce_status ce_scene_stop_sound(ce_scene scene, ce_sound sound);
CE_API ce_status ce_scene_sound_count(ce_scene scene, uint32_t* out_count);
CE_API ce_status ce_scene_request_screenshot(ce_scene scene, const ce_screenshot_desc* desc,
                                             ce_screenshot* out_screenshot);
CE_API ce_status ce_scene_screenshot_state(ce_scene scene, ce_screenshot screenshot,
                                           ce_screenshot_state* out_state);
CE_API ce_status ce_scene_screenshot_path(ce_scene scene, ce_screenshot screenshot,
                                          char* buffer, size_t* inout_size);
CE_API ce_status ce_scene_set_active_camera(ce_scene scene, ce_camera camera);
CE_API ce_status ce_scene_create_trigger(ce_scene scene, ce_actor target, float radius,
                                         const char* name, ce_trigger* out_trigger);
CE_API ce_status ce_scene_destroy_trigger(ce_scene scene, ce_trigger trigger);
CE_API ce_status ce_scene_poll_triggers(ce_scene scene, ce_actor observer,
                                        ce_trigger_events* out_events);
CE_API ce_status ce_trigger_events_count(ce_trigger_events events, size_t* out_count);
CE_API ce_status ce_trigger_events_get(ce_trigger_events events, size_t index,
                                       ce_trigger_event* out_event);
CE_API ce_status ce_trigger_events_name(ce_trigger_events events, size_t index,
                                        char* buffer, size_t* inout_size);
CE_API ce_status ce_trigger_events_target(ce_trigger_events events, size_t index,
                                          char* buffer, size_t* inout_size);
CE_API ce_status ce_trigger_events_release(ce_trigger_events events);

CE_API ce_status ce_actor_create(ce_scene scene, const ce_actor_desc* desc,
                                 ce_actor* out_actor);
CE_API ce_status ce_actor_destroy(ce_scene scene, ce_actor actor);
CE_API ce_status ce_actor_get_transform(ce_scene scene, ce_actor actor,
                                        ce_transform* out_transform);
CE_API ce_status ce_actor_set_transform(ce_scene scene, ce_actor actor,
                                        const ce_transform* transform);
CE_API ce_status ce_actor_name(ce_scene scene, ce_actor actor, char* buffer,
                               size_t* inout_size);
CE_API ce_status ce_actor_set_name(ce_scene scene, ce_actor actor, const char* name);
CE_API ce_status ce_actor_guid(ce_scene scene, ce_actor actor, char* buffer,
                               size_t* inout_size);
CE_API ce_status ce_actor_model_path(ce_scene scene, ce_actor actor, char* buffer,
                                     size_t* inout_size);
CE_API ce_status ce_actor_asset_state(ce_scene scene, ce_actor actor,
                                      ce_asset_state* out_state);
CE_API ce_status ce_actor_visible(ce_scene scene, ce_actor actor, uint8_t* out_visible);
CE_API ce_status ce_actor_set_visible(ce_scene scene, ce_actor actor, uint8_t visible);
CE_API ce_status ce_actor_get_mechanics(ce_scene scene, ce_actor actor,
                                        ce_mechanics_state* out_state);
CE_API ce_status ce_actor_set_mechanics(ce_scene scene, ce_actor actor,
                                        const ce_mechanics_state* state);
CE_API ce_status ce_actor_has_body(ce_scene scene, ce_actor actor, uint8_t* out_has_body);
CE_API ce_status ce_actor_get_bounds(ce_scene scene, ce_actor actor, ce_aabb* out_bounds);
CE_API ce_status ce_actor_get_matrix(ce_scene scene, ce_actor actor, ce_mat4* out_matrix);
CE_API ce_status ce_actor_set_matrix(ce_scene scene, ce_actor actor, const ce_mat4* matrix);
/* Material count/index refer to stored MaterialOverride rows, not mesh material
 * slots. material_get() returns the expanded state without the name; use
 * material_name() for that. override_get() sets out->name to NULL and fills
 * scalar/optional fields only; use override_name() before feeding that row back
 * to a setter. Out-of-range indices return CE_NOT_FOUND. */
CE_API ce_status ce_actor_material_count(ce_scene scene, ce_actor actor,
                                         uint32_t* out_count);
CE_API ce_status ce_actor_material_get(ce_scene scene, ce_actor actor, uint32_t index,
                                       ce_material_state* out_state);
CE_API ce_status ce_actor_material_name(ce_scene scene, ce_actor actor, uint32_t index,
                                        char* buffer, size_t* inout_size);
CE_API ce_status ce_actor_material_override_get(ce_scene scene, ce_actor actor,
                                                uint32_t index,
                                                ce_material_override* out_override);
CE_API ce_status ce_actor_material_override_name(ce_scene scene, ce_actor actor,
                                                 uint32_t index, char* buffer,
                                                 size_t* inout_size);
CE_API ce_status ce_actor_set_material_overrides(ce_scene scene, ce_actor actor,
                                                 const ce_material_override* overrides,
                                                 uint32_t count);
/* Animation reads return the SDK snapshot without waiting for a tick; writes
 * take effect on a later tick. clip_count/indices are zero-based. While the
 * player has no ready clip, play_animation returns CE_NOT_READY and
 * load_status reports "loading"/"none"/"error". */
CE_API ce_status ce_actor_animation_state(ce_scene scene, ce_actor actor,
                                          ce_animation_state* out_state);
CE_API ce_status ce_actor_animation_current_clip(ce_scene scene, ce_actor actor,
                                                 char* buffer, size_t* inout_size);
CE_API ce_status ce_actor_animation_target_clip(ce_scene scene, ce_actor actor,
                                                char* buffer, size_t* inout_size);
CE_API ce_status ce_actor_animation_load_status(ce_scene scene, ce_actor actor,
                                                char* buffer, size_t* inout_size);
CE_API ce_status ce_actor_animation_load_error(ce_scene scene, ce_actor actor,
                                               char* buffer, size_t* inout_size);
CE_API ce_status ce_actor_animation_clip_count(ce_scene scene, ce_actor actor,
                                               uint32_t* out_count);
CE_API ce_status ce_actor_animation_clip_info(ce_scene scene, ce_actor actor,
                                              uint32_t index,
                                              ce_animation_clip_info* out_info);
CE_API ce_status ce_actor_animation_clip_id(ce_scene scene, ce_actor actor,
                                            uint32_t index, char* buffer,
                                            size_t* inout_size);
CE_API ce_status ce_actor_animation_clip_name(ce_scene scene, ce_actor actor,
                                              uint32_t index, char* buffer,
                                              size_t* inout_size);
CE_API ce_status ce_actor_play_animation(ce_scene scene, ce_actor actor, const char* clip,
                                         float blend_seconds);
CE_API ce_status ce_actor_pause_animation(ce_scene scene, ce_actor actor, uint8_t paused);
CE_API ce_status ce_actor_stop_animation(ce_scene scene, ce_actor actor);
CE_API ce_status ce_actor_set_animation_speed(ce_scene scene, ce_actor actor, float speed);
CE_API ce_status ce_actor_set_animation_loop(ce_scene scene, ce_actor actor, uint8_t loop);
CE_API ce_status ce_actor_move(ce_scene scene, ce_actor actor, const ce_move_input* input);
CE_API ce_status ce_actor_get_move_state(ce_scene scene, ce_actor actor,
                                         ce_move_state* out_state);
CE_API ce_status ce_actor_set_foot_plant(ce_scene scene, ce_actor actor, const char* bone,
                                         int32_t chain_length, float damping,
                                         float weight_decay);
CE_API ce_status ce_actor_clear_foot_plant(ce_scene scene, ce_actor actor, const char* bone);

CE_API ce_status ce_model_import(ce_scene scene, const char* path,
                                 const ce_geometry_desc* desc, ce_model* out_model);
CE_API ce_status ce_model_state(ce_scene scene, ce_model model,
                                ce_asset_state* out_state);
CE_API ce_status ce_model_release(ce_scene scene, ce_model model);

CE_API ce_status ce_camera_create(ce_scene scene, const ce_camera_desc* desc,
                                  ce_camera* out_camera);
CE_API ce_status ce_camera_destroy(ce_scene scene, ce_camera camera);
CE_API ce_status ce_camera_get_pose(ce_scene scene, ce_camera camera,
                                    ce_pose* out_pose);
CE_API ce_status ce_camera_set_pose(ce_scene scene, ce_camera camera,
                                    const ce_pose* pose);
CE_API ce_status ce_camera_get_view(ce_scene scene, ce_camera camera,
                                    ce_view* out_view);
CE_API ce_status ce_camera_set_view(ce_scene scene, ce_camera camera,
                                    const ce_view* view);
CE_API ce_status ce_camera_get_projection(ce_scene scene, ce_camera camera,
                                          ce_projection* out_projection);
CE_API ce_status ce_camera_set_projection(ce_scene scene, ce_camera camera,
                                          const ce_projection* projection);
CE_API ce_status ce_camera_set_vision(ce_scene scene, ce_camera camera,
                                      const ce_vision_settings* settings);
CE_API ce_status ce_camera_set_vision_with_overrides(ce_scene scene, ce_camera camera,
                                                     const ce_vision_settings* settings,
                                                     const char* restir_settings,
                                                     const char* reblur_settings);
CE_API ce_status ce_camera_vision_render_mode(ce_scene scene, ce_camera camera,
                                              char* buffer, size_t* inout_size);
CE_API ce_status ce_camera_vision_denoiser(ce_scene scene, ce_camera camera,
                                           char* buffer, size_t* inout_size);
CE_API ce_status ce_camera_vision_denoise(ce_scene scene, ce_camera camera,
                                          uint8_t* out_denoise);

/* -----------------------------------------------------------------------------
 * Plugin host ABI (phase 1)
 *
 * A plugin is a same-process dynamic module exporting exactly the C symbol
 * `cp_plugin_entry` with type cp_plugin_entry_fn. The host calls it with
 * CP_ABI_VERSION and validates the returned descriptor header (size/version).
 *
 * The host passes a cp_host_api function table and a cp_plugin_environment to
 * the plugin's initialize callback. Strings and arrays borrowed through a call
 * or callback are UTF-8 and remain valid only until that call/callback returns;
 * the plugin copies data it needs to keep. Plugin-owned system state is opaque
 * to the host and is released by the plugin's destroy/shutdown callbacks.
 *
 * Headers use {size, version}: the producer sets size to the number of bytes it
 * wrote and version to CP_ABI_VERSION; a consumer reads only the prefix covered
 * by size. Unknown ABI versions are rejected. CEF/UI plugin hooks are phase 2;
 * this section intentionally exposes only the phase-1 services.
 * -------------------------------------------------------------------------- */

#define CP_ABI_VERSION 1u
#define CP_STRUCT_VERSION 1u

enum {
    CP_LOG_TRACE = 0,
    CP_LOG_DEBUG = 1,
    CP_LOG_INFO = 2,
    CP_LOG_WARNING = 3,
    CP_LOG_ERROR = 4,
    CP_LOG_CRITICAL = 5
};

typedef uint32_t cp_status;
enum {
    CP_OK = 0,
    CP_INVALID_ARGUMENT = 1,
    CP_NOT_FOUND = 2,
    CP_UNSUPPORTED = 3,
    CP_INTERNAL = 4
};

typedef struct cp_header {
    uint32_t size;
    uint32_t version;
} cp_header;

/* System-provider bits a phase-1 plugin may register. The values mirror the
 * engine's optional system bits without requiring the plugin to include any
 * engine C++ header. Phase 1 accepts only CP_SYSTEM_SCRIPT. */
enum {
    CP_SYSTEM_SCRIPT = 1u << 5
};

enum {
    CP_VALUE_NULL = 0,
    CP_VALUE_BOOL = 1,
    CP_VALUE_INT = 2,
    CP_VALUE_DOUBLE = 3,
    CP_VALUE_STRING = 4,
    CP_VALUE_JSON = 5
};

typedef struct cp_value {
    uint32_t type;
    uint32_t reserved;
    union {
        int32_t boolean;
        int64_t integer;
        double number;
    } scalar;
    const char* text;
    size_t text_size;
} cp_value;

typedef struct cp_input_event {
    const char* kind;
    const char* archive_session;
    const char* scene_id;
    const char* camera_id;
    const char* code;
    const char* key;
    const char* modifiers;
    const char* event;
    const char* button;
    double x, y;
    double dx, dy;
    double viewport_x, viewport_y, viewport_width, viewport_height;
} cp_input_event;

typedef struct cp_plugin_environment {
    cp_header header;
    const char* executable_directory;
    const char* runtime_root;
    const char* editor_directory;
    const char* plugin_directory;
    const char* config_json;
} cp_plugin_environment;

typedef struct cp_system_provider {
    cp_header header;
    uint32_t bit;
    const char* name;
    int32_t priority;
    int32_t target_fps;
    void* userdata;
    void* (CP_CALL* create)(void* userdata);
    void (CP_CALL* destroy)(void* state);
    cp_status (CP_CALL* initialize)(void* state);
    void (CP_CALL* update)(void* state);
    void (CP_CALL* stop)(void* state);
    void (CP_CALL* shutdown)(void* state);
    void (CP_CALL* pump_update)(void* state);
    int (CP_CALL* pump_is_running)(void* state);
    void (CP_CALL* pump_stop)(void* state);
} cp_system_provider;

typedef void (CP_CALL* cp_dynamic_visit_fn)(void* user, const char* name);
typedef void (CP_CALL* cp_dynamic_result_fn)(
    void* user, cp_status status, const cp_value* result, const char* error);
typedef void (CP_CALL* cp_signal_taken_fn)(
    void* user, uint64_t id, const char* name, const char* payload);
typedef void (CP_CALL* cp_input_event_fn)(void* user, const cp_input_event* event);

typedef struct cp_host_api {
    cp_header header;
    void (CP_CALL* log)(void* plugin_token, uint32_t level, const char* message);
    cp_status (CP_CALL* register_system_provider)(
        void* plugin_token, const cp_system_provider* provider);
    void (CP_CALL* visit_dynamic_functions)(
        void* plugin_token, cp_dynamic_visit_fn visitor, void* user);
    cp_status (CP_CALL* dynamic_call)(
        void* plugin_token, const char* name, const cp_value* args, size_t arg_count,
        cp_dynamic_result_fn on_result, void* user);
    int (CP_CALL* signal_take)(
        void* plugin_token, cp_signal_taken_fn on_taken, void* user);
    void (CP_CALL* signal_settle)(
        void* plugin_token, uint64_t id, int ok, const char* json);
    size_t (CP_CALL* input_drain)(
        void* plugin_token, cp_input_event_fn on_event, void* user);
    void (CP_CALL* set_game_input_mode)(void* plugin_token, int mode);
    int (CP_CALL* game_input_mode)(void* plugin_token);
    void (CP_CALL* request_show_window)(void* plugin_token);
} cp_host_api;

typedef struct cp_plugin {
    cp_header header;
    const char* name;
    const char* version;
    void* state;
    cp_status (CP_CALL* initialize)(
        void* state, const cp_host_api* host, void* plugin_token,
        const cp_plugin_environment* environment);
    cp_status (CP_CALL* shutdown)(
        void* state, const cp_host_api* host, void* plugin_token);
} cp_plugin;

typedef cp_status (CP_CALL* cp_plugin_entry_fn)(
    uint32_t host_abi_version, cp_plugin* out_plugin);

#ifdef __cplusplus
}
#endif

#endif /* CORONA_ENGINE_C_H */
