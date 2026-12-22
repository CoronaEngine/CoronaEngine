#pragma once
#include <CoronaEngineC.h>

// Test-only adapters for exercising the native SDK regression suite.
#ifdef __cplusplus
extern "C" {
#endif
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


const char* status_string(abi_status status);
const char* engine_last_error(void);

void engine_desc_default(engine_desc* desc, size_t size);
void scene_desc_default(scene_desc* desc, size_t size);
void geometry_desc_default(geometry_desc* desc, size_t size);
void actor_desc_default(actor_desc* desc, size_t size);
void camera_desc_default(camera_desc* desc, size_t size);
void mechanics_desc_default(mechanics_desc* desc, size_t size);
void mechanics_state_default(mechanics_state* state);
void move_input_default(move_input* input);
void environment_desc_default(environment_desc* desc, size_t size);
void mat4_identity(mat4* matrix);
void vision_settings_default(vision_settings* settings);
void sound_desc_default(sound_desc* desc, size_t size);
void screenshot_desc_default(screenshot_desc* desc, size_t size);
void material_texture_default(material_texture* texture);
void material_slot_default(material_slot* slot);
void principled_desc_default(principled_desc* desc);
void material_override_default(material_override* desc);

abi_status engine_initialize(const engine_desc* desc);
abi_status engine_shutdown(void);
uint8_t engine_initialized(void);
abi_status engine_tick(double delta_seconds);
abi_status engine_flush(void);
void engine_request_exit(void);
uint8_t engine_should_exit(void);

abi_status engine_scene_count(size_t* out_count);
abi_status engine_scene_at(size_t index, scene_handle* out_scene);

abi_status scene_create(const scene_desc* desc, scene_handle* out_scene);
abi_status scene_destroy(scene_handle scene);
abi_status scene_name(scene_handle scene, char* buffer, size_t* inout_size);
abi_status scene_set_name(scene_handle scene, const char* name);
abi_status scene_revision(scene_handle scene, uint64_t* out_revision);
abi_status scene_actor_count(scene_handle scene, size_t* out_count);
abi_status scene_actor_at(scene_handle scene, size_t index, actor_handle* out_actor);
abi_status scene_actor_by_guid(scene_handle scene, const char* guid,
                                        actor_handle* out_actor);
abi_status scene_camera_count(scene_handle scene, size_t* out_count);
abi_status scene_camera_at(scene_handle scene, size_t index, camera_handle* out_camera);
abi_status scene_active_camera(scene_handle scene, camera_handle* out_camera);
abi_status scene_set_enabled(scene_handle scene, uint8_t enabled);
abi_status scene_enabled(scene_handle scene, uint8_t* out_enabled);
abi_status scene_set_simulation_enabled(scene_handle scene, uint8_t enabled);
abi_status scene_simulation_enabled(scene_handle scene, uint8_t* out_enabled);
abi_status scene_bounds(scene_handle scene, aabb* out_bounds);
abi_status scene_assets(scene_handle scene, asset_summary* out_summary);
abi_status scene_set_environment(scene_handle scene,
                                          const environment_desc* desc);
/* A VALUE_NULL authored_lighting value preserves the current authored lighting. */
abi_status scene_set_environment_with_lighting(scene_handle scene,
                                                        const environment_desc* desc,
                                                        const reflection_value* authored_lighting);
abi_status scene_get_environment(scene_handle scene, environment_desc* out);
abi_status scene_play_sound(scene_handle scene, const sound_desc* desc,
                                     sound_handle* out_sound);
abi_status scene_stop_sound(scene_handle scene, sound_handle sound);
abi_status scene_sound_count(scene_handle scene, uint32_t* out_count);
abi_status scene_request_screenshot(scene_handle scene, const screenshot_desc* desc,
                                             screenshot_handle* out_screenshot);
abi_status scene_screenshot_state(scene_handle scene, screenshot_handle screenshot,
                                           screenshot_state* out_state);
abi_status scene_screenshot_path(scene_handle scene, screenshot_handle screenshot,
                                          char* buffer, size_t* inout_size);
abi_status scene_set_active_camera(scene_handle scene, camera_handle camera);
abi_status scene_create_trigger(scene_handle scene, actor_handle target, float radius,
                                         const char* name, trigger_handle* out_trigger);
abi_status scene_destroy_trigger(scene_handle scene, trigger_handle trigger);
abi_status scene_poll_triggers(scene_handle scene, actor_handle observer,
                                        trigger_events_handle* out_events);
abi_status trigger_events_count(trigger_events_handle events, size_t* out_count);
abi_status trigger_events_get(trigger_events_handle events, size_t index,
                                       trigger_event* out_event);
abi_status trigger_events_name(trigger_events_handle events, size_t index,
                                        char* buffer, size_t* inout_size);
abi_status trigger_events_target(trigger_events_handle events, size_t index,
                                          char* buffer, size_t* inout_size);
abi_status trigger_events_release(trigger_events_handle events);

abi_status actor_create(scene_handle scene, const actor_desc* desc,
                                 actor_handle* out_actor);
abi_status actor_destroy(scene_handle scene, actor_handle actor);
abi_status actor_get_transform(scene_handle scene, actor_handle actor,
                                        transform_data* out_transform);
abi_status actor_set_transform(scene_handle scene, actor_handle actor,
                                        const transform_data* transform);
abi_status actor_name(scene_handle scene, actor_handle actor, char* buffer,
                               size_t* inout_size);
abi_status actor_set_name(scene_handle scene, actor_handle actor, const char* name);
abi_status actor_guid(scene_handle scene, actor_handle actor, char* buffer,
                               size_t* inout_size);
abi_status actor_model_path(scene_handle scene, actor_handle actor, char* buffer,
                                     size_t* inout_size);
abi_status actor_asset_state(scene_handle scene, actor_handle actor,
                                      asset_state* out_state);
abi_status actor_visible(scene_handle scene, actor_handle actor, uint8_t* out_visible);
abi_status actor_set_visible(scene_handle scene, actor_handle actor, uint8_t visible);
abi_status actor_get_mechanics(scene_handle scene, actor_handle actor,
                                        mechanics_state* out_state);
abi_status actor_set_mechanics(scene_handle scene, actor_handle actor,
                                        const mechanics_state* state);
abi_status actor_has_body(scene_handle scene, actor_handle actor, uint8_t* out_has_body);
abi_status actor_get_bounds(scene_handle scene, actor_handle actor, aabb* out_bounds);
abi_status actor_get_matrix(scene_handle scene, actor_handle actor, mat4* out_matrix);
abi_status actor_set_matrix(scene_handle scene, actor_handle actor, const mat4* matrix);
/* Material count/index refer to stored MaterialOverride rows, not mesh material
 * slots. material_get() returns the expanded state without the name; use
 * material_name() for that. override_get() sets out->name to NULL and fills
 * scalar/optional fields only; use override_name() before feeding that row back
 * to a setter. Out-of-range indices return ABI_NOT_FOUND. */
abi_status actor_material_count(scene_handle scene, actor_handle actor,
                                         uint32_t* out_count);
abi_status actor_material_get(scene_handle scene, actor_handle actor, uint32_t index,
                                       material_state* out_state);
abi_status actor_material_name(scene_handle scene, actor_handle actor, uint32_t index,
                                        char* buffer, size_t* inout_size);
abi_status actor_material_override_get(scene_handle scene, actor_handle actor,
                                                uint32_t index,
                                                material_override* out_override);
abi_status actor_material_override_name(scene_handle scene, actor_handle actor,
                                                 uint32_t index, char* buffer,
                                                 size_t* inout_size);
abi_status actor_set_material_overrides(scene_handle scene, actor_handle actor,
                                                 const material_override* overrides,
                                                 uint32_t count);
/* Animation reads return the SDK snapshot without waiting for a tick; writes
 * take effect on a later tick. clip_count/indices are zero-based. While the
 * player has no ready clip, play_animation returns ABI_NOT_READY and
 * load_status reports "loading"/"none"/"error". */
abi_status actor_animation_state(scene_handle scene, actor_handle actor,
                                          animation_state* out_state);
abi_status actor_animation_current_clip(scene_handle scene, actor_handle actor,
                                                 char* buffer, size_t* inout_size);
abi_status actor_animation_target_clip(scene_handle scene, actor_handle actor,
                                                char* buffer, size_t* inout_size);
abi_status actor_animation_load_status(scene_handle scene, actor_handle actor,
                                                char* buffer, size_t* inout_size);
abi_status actor_animation_load_error(scene_handle scene, actor_handle actor,
                                               char* buffer, size_t* inout_size);
abi_status actor_animation_clip_count(scene_handle scene, actor_handle actor,
                                               uint32_t* out_count);
abi_status actor_animation_clip_info(scene_handle scene, actor_handle actor,
                                              uint32_t index,
                                              animation_clip_info* out_info);
abi_status actor_animation_clip_id(scene_handle scene, actor_handle actor,
                                            uint32_t index, char* buffer,
                                            size_t* inout_size);
abi_status actor_animation_clip_name(scene_handle scene, actor_handle actor,
                                              uint32_t index, char* buffer,
                                              size_t* inout_size);
abi_status actor_play_animation(scene_handle scene, actor_handle actor, const char* clip,
                                         float blend_seconds);
abi_status actor_pause_animation(scene_handle scene, actor_handle actor, uint8_t paused);
abi_status actor_stop_animation(scene_handle scene, actor_handle actor);
abi_status actor_set_animation_speed(scene_handle scene, actor_handle actor, float speed);
abi_status actor_set_animation_loop(scene_handle scene, actor_handle actor, uint8_t loop);
abi_status actor_move(scene_handle scene, actor_handle actor, const move_input* input);
abi_status actor_get_move_state(scene_handle scene, actor_handle actor,
                                         move_state* out_state);
abi_status actor_set_foot_plant(scene_handle scene, actor_handle actor, const char* bone,
                                         int32_t chain_length, float damping,
                                         float weight_decay);
abi_status actor_clear_foot_plant(scene_handle scene, actor_handle actor, const char* bone);

abi_status model_import(scene_handle scene, const char* path,
                                 const geometry_desc* desc, model_handle* out_model);
abi_status model_state(scene_handle scene, model_handle model,
                                asset_state* out_state);
abi_status model_release(scene_handle scene, model_handle model);

abi_status camera_create(scene_handle scene, const camera_desc* desc,
                                  camera_handle* out_camera);
abi_status camera_destroy(scene_handle scene, camera_handle camera);
abi_status camera_get_pose(scene_handle scene, camera_handle camera,
                                    pose_data* out_pose);
abi_status camera_set_pose(scene_handle scene, camera_handle camera,
                                    const pose_data* pose);
abi_status camera_get_view(scene_handle scene, camera_handle camera,
                                    view_data* out_view);
abi_status camera_set_view(scene_handle scene, camera_handle camera,
                                    const view_data* view);
abi_status camera_get_projection(scene_handle scene, camera_handle camera,
                                          projection_data* out_projection);
abi_status camera_set_projection(scene_handle scene, camera_handle camera,
                                          const projection_data* projection);
abi_status camera_set_vision(scene_handle scene, camera_handle camera,
                                      const vision_settings* settings);
abi_status camera_set_vision_with_overrides(scene_handle scene, camera_handle camera,
                                                     const vision_settings* settings,
                                                     const reflection_value* restir_settings,
                                                     const reflection_value* reblur_settings);
abi_status camera_vision_render_mode(scene_handle scene, camera_handle camera,
                                              char* buffer, size_t* inout_size);
abi_status camera_vision_denoiser(scene_handle scene, camera_handle camera,
                                           char* buffer, size_t* inout_size);
abi_status camera_vision_denoise(scene_handle scene, camera_handle camera,
                                          uint8_t* out_denoise);

#ifdef __cplusplus
}
#endif
