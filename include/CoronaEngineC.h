#pragma once

#ifndef CORONA_ENGINE_C_H
#define CORONA_ENGINE_C_H

/*
 * CoronaEngine scene SDK - stable C ABI.
 *
 * This header is pure C. It never includes a C++ or engine-internal header.
 * The C ABI wraps the tree-internal C++ scene SDK (src/sdk/CoronaEngine.h); objects are addressed by opaque
 * 64-bit handles, operations return abi_status, and values are written through
 * output parameters.
 *
 * Strings are UTF-8, NUL-terminated, and required to be non-null on input.
 * Input strings and arrays are borrowed only for the duration of the call.
 * Output strings use a caller-provided buffer:
 *
 *     size_t size = 0;
 *     abi_status status = scene_name(scene, NULL, &size);
 *     // status == ABI_BUFFER_TOO_SMALL and size is the required byte count
 *     // (including the terminator); call again with a buffer of that size.
 *
 * A null buffer or a buffer smaller than the required size returns
 * ABI_BUFFER_TOO_SMALL and writes the required size through inout_size.
 *
 * Handles are session-local, are not pointers, and are invalidated by their
 * owning object's destruction. A zero handle is invalid. Actor, camera, model,
 * sound, screenshot, and trigger handles are also bound to their owning scene:
 * passing one with another scene returns ABI_NOT_FOUND. Trigger-event snapshots
 * are the exception: they are created by scene_poll_triggers, are not
 * scene-bound, and stay valid until trigger_events_release() or
 * engine_shutdown(), whichever comes first. A release is consuming; releasing the
 * same snapshot twice returns ABI_NOT_FOUND. Handle values must not be persisted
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
 * later tick. engine_shutdown must not race with any other call. Each diagnostic is
 * per calling thread.
 *
 * engine_last_error() is diagnostic text for the calling thread. It is cleared at
 * the start of every status-returning call and set on failure. Async results
 * carry their own state and must not rely on the thread-local error text.
 *
 * Descriptor contract:
 *   - Descriptors start with struct_header {size, version}. Initialize them with the
 *     matching *_default(desc, size) before changing fields. The default
 *     function writes only the declared size and sets header.size to that
 *     written byte count; header.version is STRUCT_VERSION.
 *   - A function reads only fields covered by header.size. An older/smaller
 *     descriptor remains valid; appended fields are ignored. A descriptor larger
 *     than the library knows keeps its trailing bytes untouched.
 *   - header.version == 0 is invalid; a version newer than STRUCT_VERSION is
 *     rejected with ABI_UNSUPPORTED.
 *   - Input strings and pointer arrays are borrowed for the duration of the call
 *     only. The library copies what it needs before returning.
 *   - Material and appearance data appended after the Phase 2A actor shape are
 *     ignored by older libraries and cannot be read back through this header;
 *     consumers that need cross-version readback should query the returned SDK
 *     state.
 *
 * Semantics worth calling out:
 *   - engine_scene_count()/engine_scene_at() enumerate the engine's live
 *     scene list, including scenes created outside this ABI. A scene handle is a
 *     stable token while that scene is alive; if the engine destroys the scene,
 *     the handle becomes invalid and subsequent calls return ABI_NOT_FOUND. The C
 *     ABI does not own or create scene objects itself.
 *   - actor_material_count()/indices describe stored MaterialOverride rows,
 *     not mesh material slots. actor_material_get() returns an expanded
 *     MaterialState; the name is queried separately.
 *   - actor_material_override_get() sets out->name to NULL and fills only
 *     scalar/optional fields. Query the name with
 *     actor_material_override_name() before passing that row back to
 *     actor_set_material_overrides(); setters require a non-null name.
 *   - actor_play_animation() returns ABI_NOT_READY while the player has no
 *     ready clip; animation_state and load_status report "none"/"loading"/
 *     "ready"/"error" without blocking.
 *   - vision_settings values are a closed set: render_mode is one of
 *     path_tracing, restir, ssat, progressive_path_tracing, svgf; denoiser is
 *     one of scene, svgf, reblur, relax. Invalid values return
 *     ABI_INVALID_ARGUMENT.
 *   - scene_set_environment_with_lighting() with VALUE_NULL preserves
 *     the scene's current authored lighting; it does not clear it.
 *   - screenshot_desc.timings_path must be a non-null string ("" disables
 *     timings). A screenshot handle lives until its scene is destroyed or the
 *     engine is shut down; there is no separate screenshot-release function.
 *   - trigger_event.id is the SDK trigger id reported by poll_triggers; it is
 *     not a trigger_handle handle and must not be passed to scene_destroy_trigger().
 *   - actor_desc.materials/appearance are copied at actor creation. An older
 *     library that does not know those fields ignores them silently; this ABI
 *     has no way to report that the fields were not consumed.
 *
 * The installed SDK generates share/doc/corona-sdk/c-abi-reference.md
 * from this header. ABI v3 requires rebuilding all clients and plugins.
 */

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#    if defined(ABI_API_BUILD)
#        define ABI_API __declspec(dllexport)
#    elif defined(ABI_SHARED)
#        define ABI_API __declspec(dllimport)
#    else
#        define ABI_API
#    endif
#    define ABI_CALL __cdecl
#else
#    if defined(ABI_API_BUILD)
#        define ABI_API __attribute__((visibility("default")))
#    elif defined(ABI_SHARED)
#        define ABI_API __attribute__((visibility("default")))
#    else
#        define ABI_API
#    endif
#    define ABI_CALL
#endif

#if defined(_WIN32)
#    define PLUGIN_EXPORT __declspec(dllexport)
#else
#    define PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* base_types */
#define ABI_VERSION 3u
#define STRUCT_VERSION 1u

typedef uint32_t abi_status;
enum {
    ABI_OK = 0,
    ABI_INVALID_ARGUMENT = 1,
    ABI_WRONG_THREAD = 2,
    ABI_STALE_HANDLE = 3,
    ABI_NOT_FOUND = 4,
    ABI_UNSUPPORTED = 5,
    ABI_IO_ERROR = 6,
    ABI_OUT_OF_MEMORY = 7,
    ABI_SHUTTING_DOWN = 8,
    ABI_INTERNAL = 9,
    ABI_NOT_READY = 10,
    ABI_BUFFER_TOO_SMALL = 11
};

typedef struct struct_header {
    uint32_t size;
    uint32_t version;
} struct_header;

enum {
    VALUE_NULL = 0,
    VALUE_BOOL = 1,
    VALUE_INT = 2,
    VALUE_DOUBLE = 3,
    VALUE_STRING = 4,
    VALUE_LIST = 5, VALUE_MAP = 12,
    VALUE_MISSING = 6, VALUE_VOID = 7, VALUE_UINT = 8,
    VALUE_OBJECT = 9, VALUE_STRUCT = 10, VALUE_ENUM = 11
};

typedef struct reflection_id {
    uint64_t registry, serial;
} reflection_id;

/* Initialize unused fields to zero. VALUE_OBJECT, VALUE_STRUCT and VALUE_ENUM
 * carry type_id and handle. Pass those values back unchanged. An enum also
 * reports its underlying integer converted to uint64_t in scalar.unsigned_integer.
 * Strings are length-delimited and may contain embedded NUL bytes.
 * LIST and MAP borrow count items, recursively composed of null, scalars,
 * strings, lists and maps. MAP also borrows count unique VALUE_STRING keys.
 * Empty containers may use NULL arrays. Maximum nesting depth is 64. */
typedef struct reflection_value {
    uint32_t type;
    uint32_t reserved;
    union {
        int32_t boolean;
        int64_t integer;
        uint64_t unsigned_integer;
        double number;
    } scalar;
    const char* text;
    size_t text_size;
    reflection_id type_id;
    uint64_t handle;
    const struct reflection_value* items;
    const struct reflection_value* keys;
    size_t count;
} reflection_value;

typedef struct scene_handle { uint64_t bits; } scene_handle;
typedef struct actor_handle { uint64_t bits; } actor_handle;
typedef struct camera_handle { uint64_t bits; } camera_handle;
typedef struct model_handle { uint64_t bits; } model_handle;
typedef struct sound_handle { uint64_t bits; } sound_handle;
typedef struct screenshot_handle { uint64_t bits; } screenshot_handle;
typedef struct trigger_handle { uint64_t bits; } trigger_handle;
typedef struct trigger_events_handle { uint64_t bits; } trigger_events_handle;

typedef struct vec3 {
    float x, y, z;
} vec3;

/* Euler angles in radians, applied X then Y then Z (qz * qy * qx). */
typedef struct euler_radians {
    float pitch, yaw, roll;
} euler_radians;

typedef struct transform_data {
    vec3 position;
    euler_radians rotation;
    vec3 scale;
} transform_data;

typedef struct aabb {
    vec3 min;
    vec3 max;
} aabb;

typedef struct pose_data {
    vec3 position;
    vec3 forward;
    vec3 world_up;
    float fov;
} pose_data;

typedef struct view_data {
    uint8_t open;
    int32_t width;
    int32_t height;
} view_data;

typedef struct projection_data {
    float near_plane;
    float far_plane;
    uint8_t mirrored;
} projection_data;

/* Column-major 4x4 matrix: m[column * 4 + row], matching ktm::fmat4x4. */
typedef struct mat4 {
    float m[16];
} mat4;

/* Closed value sets: render_mode = path_tracing | restir | ssat |
 * progressive_path_tracing | svgf; denoiser = scene | svgf | reblur | relax.
 * Strings are borrowed for the call. */
typedef struct vision_settings {
    const char* render_mode; /* borrowed for the call */
    const char* denoiser;
    uint8_t denoise;
} vision_settings;

#define SYSTEM_GEOMETRY  (1u << 0)
#define SYSTEM_MECHANICS (1u << 1)
#define SYSTEM_OPTICS    (1u << 2)
#define SYSTEM_DISPLAY   (1u << 3)
#define SYSTEM_ACOUSTICS (1u << 4)
#define SYSTEM_SCRIPT    (1u << 5)
#define SYSTEM_NETWORK   (1u << 6)
#define SYSTEM_UI        (1u << 7)
#define SYSTEMS_SCENE \
    (SYSTEM_GEOMETRY | SYSTEM_MECHANICS | SYSTEM_OPTICS | SYSTEM_ACOUSTICS)

typedef uint32_t asset_state;
enum {
    ASSET_QUEUED = 0,
    ASSET_LOADING = 1,
    ASSET_READY = 2,
    ASSET_FAILED = 3
};

typedef struct asset_summary {
    uint32_t ready;
    uint32_t loading;
    uint32_t failed;
} asset_summary;

typedef uint32_t body_type;
enum {
    BODY_STATIC = 0,
    BODY_DYNAMIC = 1,
    BODY_PHANTOM = 2,
    BODY_KINEMATIC = 3
};

typedef struct mechanics_desc {
    struct_header header;
    uint32_t body;
    float mass;
    float restitution;
    float damping;
    uint8_t lock_linear[3];
    uint8_t lock_angular[3];
} mechanics_desc;

typedef struct mechanics_state {
    uint32_t body;
    float mass;
    float restitution;
    float damping;
    uint8_t lock_linear[3];
    uint8_t lock_angular[3];
} mechanics_state;

typedef struct move_input {
    vec3 velocity;
    float dt;
    uint8_t jump;
    uint8_t turn;
    float facing;
} move_input;

typedef struct move_state {
    uint8_t valid;
    uint8_t in_flight;
    abi_status status;
    vec3 position;
    vec3 normal;
    vec3 rotation;
    uint8_t grounded;
    uint8_t ceiling;
    uint8_t collided;
} move_state;

typedef struct environment_desc {
    struct_header header;
    vec3 sun_direction;
    float sun_intensity;
    float sky_intensity;
    vec3 gravity;
    float floor_y;
    float floor_restitution;
    float fixed_dt;
} environment_desc;

typedef struct color4 {
    float r, g, b, a;
} color4;

typedef struct material_texture {
    const char* path;
    const char* encoding;
    uint8_t has_resource_id;
    uint64_t resource_id;
    float uv[9]; /* row-major affine UV transform */
    const char* wrap;
    const char* filter;
} material_texture;

typedef struct material_slot {
    uint8_t has_constant;
    vec3 constant;
    uint8_t has_texture;
    material_texture texture;
    uint8_t texture_sqrt;
} material_slot;

typedef struct principled_desc {
    const char* material;
    uint8_t has_index;
    uint32_t index;
    material_slot base_color;
    material_slot roughness;
    material_slot metallic;
    material_slot transmission;
    material_slot coat;
    material_slot coat_roughness;
    uint8_t has_normal;
    material_texture normal;
    uint8_t has_emission;
    material_slot emission;
    uint8_t two_sided;
} principled_desc;

typedef struct material_override {
    const char* name;
    uint8_t has_index;
    uint32_t index;
    uint8_t has_base_color;
    color4 base_color;
    uint8_t has_emissive;
    vec3 emissive;
    uint8_t has_specular_color;
    vec3 specular_color;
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
} material_override;

typedef struct material_state {
    color4 base_color;
    vec3 emissive;
    vec3 specular_color;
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
} material_state;

typedef struct animation_state {
    uint32_t clip_count;
    double time_seconds;
    float transition_weight;
    double speed_scale;
    uint8_t paused;
    uint8_t loop;
    uint8_t finished;
} animation_state;

typedef struct animation_clip_info {
    double duration_seconds;
} animation_clip_info;

typedef struct trigger_event {
    uint64_t id; /* TriggerId from the SDK, not a trigger_handle handle */
    uint8_t entered;
} trigger_event;

/*
 * Descriptors start with a struct_header. Use the matching *_default function
 * first, passing sizeof(*desc) as size, then overwrite the fields you need.
 * The function writes at most min(size, the library's known structure size),
 * stamps header.size with the number of bytes it actually wrote, and does not
 * preserve values written beforehand.
 *
 * The library validates header.size/header.version on input. A version newer
 * than the library supports is rejected with ABI_UNSUPPORTED; a structure
 * smaller than the library's initial shape is rejected with
 * ABI_INVALID_ARGUMENT. Larger structures are accepted and fields beyond the
 * library's known shape are ignored. Output structures are written only within
 * the caller's declared size. The size argument to *_default is the
 * caller's buffer capacity; it lets an older caller use the same helper with a
 * newer library without having memory beyond its descriptor overwritten.
 */
typedef struct engine_desc {
    struct_header header;
    uint32_t systems;
    uint32_t tick_rate;
} engine_desc;

typedef struct scene_desc {
    struct_header header;
    const char* name; /* borrowed for the call; "" is valid */
} scene_desc;

typedef struct geometry_desc {
    struct_header header;
    const char* model; /* borrowed for the call; "" means no model path */
    model_handle model_handle; /* C ABI model handle; zero means no reused import */
    uint32_t import_flags;
    float scale;
} geometry_desc;

typedef struct actor_desc {
    struct_header header;
    const char* name;
    const char* guid;
    transform_data transform;
    uint8_t visible;      /* 0 or 1 */
    uint8_t has_geometry; /* 0 or 1 */
    geometry_desc geometry;
    /* Appended after the Phase 1 shape; older descriptors omit these fields. */
    uint8_t has_mechanics; /* 0 or 1 */
    mechanics_desc mechanics;
    /* Appended after the Phase 2A shape; older descriptors omit these fields. */
    const material_override* materials; /* borrowed for the call */
    size_t material_count;
    uint8_t has_appearance; /* 0 or 1 */
    principled_desc appearance;
} actor_desc;

typedef struct camera_desc {
    struct_header header;
    pose_data pose;
    view_data view;
    projection_data projection;
} camera_desc;

typedef struct sound_desc {
    struct_header header;
    const char* path; /* borrowed for the call; "" is rejected by the SDK */
    float volume;
    uint8_t loop;
    actor_handle source; /* zero = scene sound; otherwise an actor in the same scene */
} sound_desc;

typedef struct screenshot_desc {
    struct_header header;
    const char* path; /* borrowed for the call; "" is rejected */
    camera_handle camera; /* zero = active camera; otherwise a camera in the same scene */
    uint32_t render_frames;
    uint32_t warmup_frames;
    const char* timings_path; /* required, non-null; "" disables timings */
} screenshot_desc;

typedef struct screenshot_state {
    uint8_t done;
    uint8_t ok;
    abi_status status;
} screenshot_state;

ABI_API uint32_t abi_version(void);
ABI_API const char* status_string(abi_status status);
ABI_API const char* engine_last_error(void);

ABI_API void engine_desc_default(engine_desc* desc, size_t size);
ABI_API void scene_desc_default(scene_desc* desc, size_t size);
ABI_API void geometry_desc_default(geometry_desc* desc, size_t size);
ABI_API void actor_desc_default(actor_desc* desc, size_t size);
ABI_API void camera_desc_default(camera_desc* desc, size_t size);
ABI_API void mechanics_desc_default(mechanics_desc* desc, size_t size);
ABI_API void mechanics_state_default(mechanics_state* state);
ABI_API void move_input_default(move_input* input);
ABI_API void environment_desc_default(environment_desc* desc, size_t size);
ABI_API void mat4_identity(mat4* matrix);
ABI_API void vision_settings_default(vision_settings* settings);
ABI_API void sound_desc_default(sound_desc* desc, size_t size);
ABI_API void screenshot_desc_default(screenshot_desc* desc, size_t size);
ABI_API void material_texture_default(material_texture* texture);
ABI_API void material_slot_default(material_slot* slot);
ABI_API void principled_desc_default(principled_desc* desc);
ABI_API void material_override_default(material_override* desc);

ABI_API abi_status engine_initialize(const engine_desc* desc);
ABI_API abi_status engine_shutdown(void);
ABI_API uint8_t engine_initialized(void);
ABI_API abi_status engine_tick(double delta_seconds);
ABI_API abi_status engine_flush(void);
ABI_API void engine_request_exit(void);
ABI_API uint8_t engine_should_exit(void);

ABI_API abi_status engine_scene_count(size_t* out_count);
ABI_API abi_status engine_scene_at(size_t index, scene_handle* out_scene);

ABI_API abi_status scene_create(const scene_desc* desc, scene_handle* out_scene);
ABI_API abi_status scene_destroy(scene_handle scene);
ABI_API abi_status scene_name(scene_handle scene, char* buffer, size_t* inout_size);
ABI_API abi_status scene_set_name(scene_handle scene, const char* name);
ABI_API abi_status scene_revision(scene_handle scene, uint64_t* out_revision);
ABI_API abi_status scene_actor_count(scene_handle scene, size_t* out_count);
ABI_API abi_status scene_actor_at(scene_handle scene, size_t index, actor_handle* out_actor);
ABI_API abi_status scene_actor_by_guid(scene_handle scene, const char* guid,
                                        actor_handle* out_actor);
ABI_API abi_status scene_camera_count(scene_handle scene, size_t* out_count);
ABI_API abi_status scene_camera_at(scene_handle scene, size_t index, camera_handle* out_camera);
ABI_API abi_status scene_active_camera(scene_handle scene, camera_handle* out_camera);
ABI_API abi_status scene_set_enabled(scene_handle scene, uint8_t enabled);
ABI_API abi_status scene_enabled(scene_handle scene, uint8_t* out_enabled);
ABI_API abi_status scene_set_simulation_enabled(scene_handle scene, uint8_t enabled);
ABI_API abi_status scene_simulation_enabled(scene_handle scene, uint8_t* out_enabled);
ABI_API abi_status scene_bounds(scene_handle scene, aabb* out_bounds);
ABI_API abi_status scene_assets(scene_handle scene, asset_summary* out_summary);
ABI_API abi_status scene_set_environment(scene_handle scene,
                                          const environment_desc* desc);
/* A VALUE_NULL authored_lighting value preserves the current authored lighting. */
ABI_API abi_status scene_set_environment_with_lighting(scene_handle scene,
                                                        const environment_desc* desc,
                                                        const reflection_value* authored_lighting);
ABI_API abi_status scene_get_environment(scene_handle scene, environment_desc* out);
ABI_API abi_status scene_play_sound(scene_handle scene, const sound_desc* desc,
                                     sound_handle* out_sound);
ABI_API abi_status scene_stop_sound(scene_handle scene, sound_handle sound);
ABI_API abi_status scene_sound_count(scene_handle scene, uint32_t* out_count);
ABI_API abi_status scene_request_screenshot(scene_handle scene, const screenshot_desc* desc,
                                             screenshot_handle* out_screenshot);
ABI_API abi_status scene_screenshot_state(scene_handle scene, screenshot_handle screenshot,
                                           screenshot_state* out_state);
ABI_API abi_status scene_screenshot_path(scene_handle scene, screenshot_handle screenshot,
                                          char* buffer, size_t* inout_size);
ABI_API abi_status scene_set_active_camera(scene_handle scene, camera_handle camera);
ABI_API abi_status scene_create_trigger(scene_handle scene, actor_handle target, float radius,
                                         const char* name, trigger_handle* out_trigger);
ABI_API abi_status scene_destroy_trigger(scene_handle scene, trigger_handle trigger);
ABI_API abi_status scene_poll_triggers(scene_handle scene, actor_handle observer,
                                        trigger_events_handle* out_events);
ABI_API abi_status trigger_events_count(trigger_events_handle events, size_t* out_count);
ABI_API abi_status trigger_events_get(trigger_events_handle events, size_t index,
                                       trigger_event* out_event);
ABI_API abi_status trigger_events_name(trigger_events_handle events, size_t index,
                                        char* buffer, size_t* inout_size);
ABI_API abi_status trigger_events_target(trigger_events_handle events, size_t index,
                                          char* buffer, size_t* inout_size);
ABI_API abi_status trigger_events_release(trigger_events_handle events);

ABI_API abi_status actor_create(scene_handle scene, const actor_desc* desc,
                                 actor_handle* out_actor);
ABI_API abi_status actor_destroy(scene_handle scene, actor_handle actor);
ABI_API abi_status actor_get_transform(scene_handle scene, actor_handle actor,
                                        transform_data* out_transform);
ABI_API abi_status actor_set_transform(scene_handle scene, actor_handle actor,
                                        const transform_data* transform);
ABI_API abi_status actor_name(scene_handle scene, actor_handle actor, char* buffer,
                               size_t* inout_size);
ABI_API abi_status actor_set_name(scene_handle scene, actor_handle actor, const char* name);
ABI_API abi_status actor_guid(scene_handle scene, actor_handle actor, char* buffer,
                               size_t* inout_size);
ABI_API abi_status actor_model_path(scene_handle scene, actor_handle actor, char* buffer,
                                     size_t* inout_size);
ABI_API abi_status actor_asset_state(scene_handle scene, actor_handle actor,
                                      asset_state* out_state);
ABI_API abi_status actor_visible(scene_handle scene, actor_handle actor, uint8_t* out_visible);
ABI_API abi_status actor_set_visible(scene_handle scene, actor_handle actor, uint8_t visible);
ABI_API abi_status actor_get_mechanics(scene_handle scene, actor_handle actor,
                                        mechanics_state* out_state);
ABI_API abi_status actor_set_mechanics(scene_handle scene, actor_handle actor,
                                        const mechanics_state* state);
ABI_API abi_status actor_has_body(scene_handle scene, actor_handle actor, uint8_t* out_has_body);
ABI_API abi_status actor_get_bounds(scene_handle scene, actor_handle actor, aabb* out_bounds);
ABI_API abi_status actor_get_matrix(scene_handle scene, actor_handle actor, mat4* out_matrix);
ABI_API abi_status actor_set_matrix(scene_handle scene, actor_handle actor, const mat4* matrix);
/* Material count/index refer to stored MaterialOverride rows, not mesh material
 * slots. material_get() returns the expanded state without the name; use
 * material_name() for that. override_get() sets out->name to NULL and fills
 * scalar/optional fields only; use override_name() before feeding that row back
 * to a setter. Out-of-range indices return ABI_NOT_FOUND. */
ABI_API abi_status actor_material_count(scene_handle scene, actor_handle actor,
                                         uint32_t* out_count);
ABI_API abi_status actor_material_get(scene_handle scene, actor_handle actor, uint32_t index,
                                       material_state* out_state);
ABI_API abi_status actor_material_name(scene_handle scene, actor_handle actor, uint32_t index,
                                        char* buffer, size_t* inout_size);
ABI_API abi_status actor_material_override_get(scene_handle scene, actor_handle actor,
                                                uint32_t index,
                                                material_override* out_override);
ABI_API abi_status actor_material_override_name(scene_handle scene, actor_handle actor,
                                                 uint32_t index, char* buffer,
                                                 size_t* inout_size);
ABI_API abi_status actor_set_material_overrides(scene_handle scene, actor_handle actor,
                                                 const material_override* overrides,
                                                 uint32_t count);
/* Animation reads return the SDK snapshot without waiting for a tick; writes
 * take effect on a later tick. clip_count/indices are zero-based. While the
 * player has no ready clip, play_animation returns ABI_NOT_READY and
 * load_status reports "loading"/"none"/"error". */
ABI_API abi_status actor_animation_state(scene_handle scene, actor_handle actor,
                                          animation_state* out_state);
ABI_API abi_status actor_animation_current_clip(scene_handle scene, actor_handle actor,
                                                 char* buffer, size_t* inout_size);
ABI_API abi_status actor_animation_target_clip(scene_handle scene, actor_handle actor,
                                                char* buffer, size_t* inout_size);
ABI_API abi_status actor_animation_load_status(scene_handle scene, actor_handle actor,
                                                char* buffer, size_t* inout_size);
ABI_API abi_status actor_animation_load_error(scene_handle scene, actor_handle actor,
                                               char* buffer, size_t* inout_size);
ABI_API abi_status actor_animation_clip_count(scene_handle scene, actor_handle actor,
                                               uint32_t* out_count);
ABI_API abi_status actor_animation_clip_info(scene_handle scene, actor_handle actor,
                                              uint32_t index,
                                              animation_clip_info* out_info);
ABI_API abi_status actor_animation_clip_id(scene_handle scene, actor_handle actor,
                                            uint32_t index, char* buffer,
                                            size_t* inout_size);
ABI_API abi_status actor_animation_clip_name(scene_handle scene, actor_handle actor,
                                              uint32_t index, char* buffer,
                                              size_t* inout_size);
ABI_API abi_status actor_play_animation(scene_handle scene, actor_handle actor, const char* clip,
                                         float blend_seconds);
ABI_API abi_status actor_pause_animation(scene_handle scene, actor_handle actor, uint8_t paused);
ABI_API abi_status actor_stop_animation(scene_handle scene, actor_handle actor);
ABI_API abi_status actor_set_animation_speed(scene_handle scene, actor_handle actor, float speed);
ABI_API abi_status actor_set_animation_loop(scene_handle scene, actor_handle actor, uint8_t loop);
ABI_API abi_status actor_move(scene_handle scene, actor_handle actor, const move_input* input);
ABI_API abi_status actor_get_move_state(scene_handle scene, actor_handle actor,
                                         move_state* out_state);
ABI_API abi_status actor_set_foot_plant(scene_handle scene, actor_handle actor, const char* bone,
                                         int32_t chain_length, float damping,
                                         float weight_decay);
ABI_API abi_status actor_clear_foot_plant(scene_handle scene, actor_handle actor, const char* bone);

ABI_API abi_status model_import(scene_handle scene, const char* path,
                                 const geometry_desc* desc, model_handle* out_model);
ABI_API abi_status model_state(scene_handle scene, model_handle model,
                                asset_state* out_state);
ABI_API abi_status model_release(scene_handle scene, model_handle model);

ABI_API abi_status camera_create(scene_handle scene, const camera_desc* desc,
                                  camera_handle* out_camera);
ABI_API abi_status camera_destroy(scene_handle scene, camera_handle camera);
ABI_API abi_status camera_get_pose(scene_handle scene, camera_handle camera,
                                    pose_data* out_pose);
ABI_API abi_status camera_set_pose(scene_handle scene, camera_handle camera,
                                    const pose_data* pose);
ABI_API abi_status camera_get_view(scene_handle scene, camera_handle camera,
                                    view_data* out_view);
ABI_API abi_status camera_set_view(scene_handle scene, camera_handle camera,
                                    const view_data* view);
ABI_API abi_status camera_get_projection(scene_handle scene, camera_handle camera,
                                          projection_data* out_projection);
ABI_API abi_status camera_set_projection(scene_handle scene, camera_handle camera,
                                          const projection_data* projection);
ABI_API abi_status camera_set_vision(scene_handle scene, camera_handle camera,
                                      const vision_settings* settings);
ABI_API abi_status camera_set_vision_with_overrides(scene_handle scene, camera_handle camera,
                                                     const vision_settings* settings,
                                                     const reflection_value* restir_settings,
                                                     const reflection_value* reblur_settings);
ABI_API abi_status camera_vision_render_mode(scene_handle scene, camera_handle camera,
                                              char* buffer, size_t* inout_size);
ABI_API abi_status camera_vision_denoiser(scene_handle scene, camera_handle camera,
                                           char* buffer, size_t* inout_size);
ABI_API abi_status camera_vision_denoise(scene_handle scene, camera_handle camera,
                                          uint8_t* out_denoise);

/* reflection_api
 * Obtain this table from the SDK or the plugin host using ABI_VERSION.
 * Both return NULL for unknown versions. Check header.size before use.
 * Function and type IDs belong to one registry and expire on unregistration.
 * Global functions use invoke or invoke_id. Methods use invoke_method with
 * the local name (e.g. "read" for "Counter.read") and an object handle.
 */
typedef struct reflection_metadata {
    const char* key;
    reflection_value value;
} reflection_metadata;

typedef struct reflection_parameter {
    const char* name;
    reflection_id type;
    reflection_value default_value; /* VALUE_MISSING when required */
} reflection_parameter;

typedef struct reflection_function {
    const char* name;
    reflection_id id, owner, return_type;
    const reflection_parameter* parameters;
    size_t parameter_count;
    const reflection_metadata* metadata;
    size_t metadata_count;
    uint32_t is_variadic, is_const, thread_bound;
} reflection_function;

typedef struct reflection_member {
    const char* name;
    reflection_id type;
    uint32_t writable;
    const reflection_metadata* metadata;
    size_t metadata_count;
} reflection_member;

enum { REFLECTION_BUILTIN, REFLECTION_STRUCTURE, REFLECTION_ENUMERATION, REFLECTION_OBJECT };
typedef struct reflection_type {
    const char* name;
    reflection_id id, underlying_type;
    uint32_t kind;
    const reflection_member* fields;
    size_t field_count;
    const reflection_member* properties;
    size_t property_count;
    const reflection_function* methods;
    size_t method_count;
    const reflection_metadata* values; /* enum constants */
    size_t value_count;
    const reflection_metadata* metadata;
    size_t metadata_count;
} reflection_type;

/* Synchronous script-visible views. All pointers and handles are borrowed until
 * callback return. retain makes an independent handle, released with release.
 * A retained object reference remains weak. Strings are length-delimited UTF-8.
 * invoke returns delivery status. The callback receives the operation status
 * exactly once unless the callback itself is null. Missing selects a default,
 * null is an explicit argument, and void is a result only. */
typedef void (ABI_CALL* reflection_visit_fn)(void* user, const reflection_function* function);
typedef void (ABI_CALL* reflection_type_visit_fn)(void* user, const reflection_type* type);
typedef void (ABI_CALL* reflection_result_fn)(
    void* user, abi_status status, const reflection_value* result, const char* error);
typedef struct reflection_api {
    struct_header header;
    abi_status (ABI_CALL* visit_functions)(reflection_visit_fn visitor, void* user);
    abi_status (ABI_CALL* visit_types)(reflection_type_visit_fn visitor, void* user);
    abi_status (ABI_CALL* invoke)(const char* name, const reflection_value* args, size_t count,
                                  reflection_result_fn result, void* user);
    abi_status (ABI_CALL* invoke_id)(reflection_id id, const reflection_value* args, size_t count,
                                     reflection_result_fn result, void* user);
    abi_status (ABI_CALL* invoke_method)(uint64_t handle, const char* name,
        const reflection_value* args, size_t count, reflection_result_fn result, void* user);
    abi_status (ABI_CALL* get)(uint64_t handle, const char* name, reflection_result_fn result, void* user);
    /* Struct writes return a new value. Object writes return void. */
    abi_status (ABI_CALL* set)(uint64_t handle, const char* name, const reflection_value* value,
                               reflection_result_fn result, void* user);
    abi_status (ABI_CALL* retain)(uint64_t borrowed, uint64_t* owned);
    abi_status (ABI_CALL* release)(uint64_t owned);
} reflection_api;

ABI_API const reflection_api* ABI_CALL get_reflection_api(uint32_t version);

/* -----------------------------------------------------------------------------
 * Plugin host ABI
 *
 * A plugin is a same-process dynamic module exporting exactly the C symbol
 * `plugin_entry` with type plugin_entry_fn. The host calls it with
 * ABI_VERSION and the capacity of out_plugin in bytes, then validates the returned descriptor header (size/version).
 *
 * The host passes a plugin_host_api function table and a plugin_environment to
 * the plugin's initialize callback. Strings and arrays borrowed through a call
 * or callback are UTF-8 and remain valid only until that call/callback returns;
 * the plugin copies data it needs to keep. Plugin-owned system state is opaque
 * to the host and is released by the plugin's destroy/shutdown callbacks.
 *
 * Headers use {size, version}: the producer sets size to the number of bytes it
 * wrote and version to ABI_VERSION; a consumer reads only the prefix covered
 * by size. Unknown ABI versions are rejected.
 * -------------------------------------------------------------------------- */


enum {
    LOG_LEVEL_TRACE = 0,
    LOG_LEVEL_DEBUG = 1,
    LOG_LEVEL_INFO = 2,
    LOG_LEVEL_WARNING = 3,
    LOG_LEVEL_ERROR = 4,
    LOG_LEVEL_CRITICAL = 5
};

typedef struct input_event {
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
} input_event;

typedef struct plugin_environment {
    struct_header header;
    const char* executable_directory;
    const char* runtime_root;
    const char* editor_directory;
    const char* plugin_directory;
    const reflection_value* config; /* optional borrowed map */
} plugin_environment;

typedef struct system_provider {
    struct_header header;
    uint32_t bit;
    const char* name;
    int32_t priority;
    int32_t target_fps;
    void* userdata;
    void* (ABI_CALL* create)(void* userdata);
    void (ABI_CALL* destroy)(void* state);
    abi_status (ABI_CALL* initialize)(void* state);
    void (ABI_CALL* update)(void* state);
    void (ABI_CALL* stop)(void* state);
    void (ABI_CALL* shutdown)(void* state);
    void (ABI_CALL* pump_update)(void* state);
    int (ABI_CALL* pump_is_running)(void* state);
    void (ABI_CALL* pump_stop)(void* state);
} system_provider;

typedef void (ABI_CALL* signal_taken_fn)(
    void* user, uint64_t id, const char* name, const reflection_value* payload);
typedef void (ABI_CALL* input_event_fn)(void* user, const input_event* event);

typedef struct plugin_host_api {
    struct_header header;
    void (ABI_CALL* log)(void* plugin_token, uint32_t level, const char* message);
    abi_status (ABI_CALL* register_system_provider)(
        void* plugin_token, const system_provider* provider);
    const reflection_api* (ABI_CALL* get_reflection_api)(void* plugin_token, uint32_t version);
    int (ABI_CALL* signal_take)(
        void* plugin_token, signal_taken_fn on_taken, void* user);
    void (ABI_CALL* signal_settle)(
        void* plugin_token, uint64_t id, int ok, const reflection_value* result);
    size_t (ABI_CALL* input_drain)(
        void* plugin_token, input_event_fn on_event, void* user);
    void (ABI_CALL* set_game_input_mode)(void* plugin_token, int mode);
    int (ABI_CALL* game_input_mode)(void* plugin_token);
    void (ABI_CALL* request_show_window)(void* plugin_token);
} plugin_host_api;

typedef struct plugin_desc {
    struct_header header;
    const char* name;
    const char* version;
    void* state;
    abi_status (ABI_CALL* initialize)(
        void* state, const plugin_host_api* host, void* plugin_token,
        const plugin_environment* environment);
    abi_status (ABI_CALL* shutdown)(
        void* state, const plugin_host_api* host, void* plugin_token);
} plugin_desc;

typedef abi_status (ABI_CALL* plugin_entry_fn)(
    uint32_t host_abi_version, plugin_desc* out_plugin, uint32_t capacity);

#ifdef __cplusplus
}
#endif

#endif /* CORONA_ENGINE_C_H */
