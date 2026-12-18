// The C ABI is a binary contract: keep its C and C++ layouts pinned explicitly.
#include <CoronaEngineC.h>

#include <cstddef>

static_assert(sizeof(void*) == 8, "the C ABI targets 64-bit hosts");
static_assert(sizeof(ce_header) == 8);
static_assert(sizeof(ce_scene) == 8);
static_assert(sizeof(ce_actor) == 8);
static_assert(sizeof(ce_camera) == 8);
static_assert(sizeof(ce_model) == 8);
static_assert(sizeof(ce_sound) == 8);
static_assert(sizeof(ce_sound_desc) == 32);
static_assert(offsetof(ce_sound_desc, path) == 8);
static_assert(offsetof(ce_sound_desc, volume) == 16);
static_assert(offsetof(ce_sound_desc, loop) == 20);
static_assert(offsetof(ce_sound_desc, source) == 24);
static_assert(sizeof(ce_screenshot) == 8);
static_assert(sizeof(ce_screenshot_desc) == 40);
static_assert(offsetof(ce_screenshot_desc, path) == 8);
static_assert(offsetof(ce_screenshot_desc, camera) == 16);
static_assert(offsetof(ce_screenshot_desc, render_frames) == 24);
static_assert(offsetof(ce_screenshot_desc, warmup_frames) == 28);
static_assert(offsetof(ce_screenshot_desc, timings_path) == 32);
static_assert(sizeof(ce_screenshot_state) == 8);
static_assert(offsetof(ce_screenshot_state, status) == 4);

static_assert(sizeof(ce_vec3) == 12);
static_assert(sizeof(ce_euler_radians) == 12);
static_assert(sizeof(ce_transform) == 36);
static_assert(sizeof(ce_aabb) == 24);
static_assert(sizeof(ce_pose) == 40);
static_assert(sizeof(ce_view) == 12);
static_assert(offsetof(ce_view, open) == 0);
static_assert(offsetof(ce_view, width) == 4);
static_assert(offsetof(ce_view, height) == 8);
static_assert(sizeof(ce_projection) == 12);
static_assert(offsetof(ce_projection, mirrored) == 8);
static_assert(sizeof(ce_asset_summary) == 12);
static_assert(sizeof(ce_mat4) == 64);
static_assert(offsetof(ce_mat4, m) == 0);
static_assert(sizeof(ce_vision_settings) == 24);
static_assert(offsetof(ce_vision_settings, render_mode) == 0);
static_assert(offsetof(ce_vision_settings, denoiser) == 8);
static_assert(offsetof(ce_vision_settings, denoise) == 16);
static_assert(sizeof(ce_mechanics_desc) == 32);
static_assert(offsetof(ce_mechanics_desc, body) == 8);
static_assert(offsetof(ce_mechanics_desc, mass) == 12);
static_assert(offsetof(ce_mechanics_desc, lock_linear) == 24);
static_assert(offsetof(ce_mechanics_desc, lock_angular) == 27);
static_assert(sizeof(ce_mechanics_state) == 24);
static_assert(offsetof(ce_mechanics_state, lock_linear) == 16);
static_assert(offsetof(ce_mechanics_state, lock_angular) == 19);
static_assert(sizeof(ce_move_input) == 24);
static_assert(offsetof(ce_move_input, velocity) == 0);
static_assert(offsetof(ce_move_input, dt) == 12);
static_assert(offsetof(ce_move_input, jump) == 16);
static_assert(offsetof(ce_move_input, turn) == 17);
static_assert(offsetof(ce_move_input, facing) == 20);
static_assert(sizeof(ce_move_state) == 48);
static_assert(offsetof(ce_move_state, status) == 4);
static_assert(offsetof(ce_move_state, position) == 8);
static_assert(offsetof(ce_move_state, normal) == 20);
static_assert(offsetof(ce_move_state, rotation) == 32);
static_assert(offsetof(ce_move_state, grounded) == 44);
static_assert(offsetof(ce_move_state, ceiling) == 45);
static_assert(offsetof(ce_move_state, collided) == 46);
static_assert(sizeof(ce_environment_desc) == 52);
static_assert(offsetof(ce_environment_desc, sun_direction) == 8);
static_assert(offsetof(ce_environment_desc, sun_intensity) == 20);
static_assert(offsetof(ce_environment_desc, sky_intensity) == 24);
static_assert(offsetof(ce_environment_desc, gravity) == 28);
static_assert(offsetof(ce_environment_desc, floor_y) == 40);
static_assert(offsetof(ce_environment_desc, floor_restitution) == 44);
static_assert(offsetof(ce_environment_desc, fixed_dt) == 48);

static_assert(sizeof(ce_engine_desc) == 16);
static_assert(offsetof(ce_engine_desc, systems) == 8);
static_assert(offsetof(ce_engine_desc, tick_rate) == 12);
static_assert(sizeof(ce_scene_desc) == 16);
static_assert(offsetof(ce_scene_desc, name) == 8);
static_assert(sizeof(ce_geometry_desc) == 32);
static_assert(offsetof(ce_geometry_desc, model) == 8);
static_assert(offsetof(ce_geometry_desc, model_handle) == 16);
static_assert(offsetof(ce_geometry_desc, import_flags) == 24);
static_assert(offsetof(ce_geometry_desc, scale) == 28);
static_assert(sizeof(ce_actor_desc) == 136);
static_assert(offsetof(ce_actor_desc, name) == 8);
static_assert(offsetof(ce_actor_desc, guid) == 16);
static_assert(offsetof(ce_actor_desc, transform) == 24);
static_assert(offsetof(ce_actor_desc, visible) == 60);
static_assert(offsetof(ce_actor_desc, has_geometry) == 61);
static_assert(offsetof(ce_actor_desc, geometry) == 64);
static_assert(offsetof(ce_actor_desc, has_mechanics) == 96);
static_assert(offsetof(ce_actor_desc, mechanics) == 100);
static_assert(sizeof(ce_camera_desc) == 72);
static_assert(offsetof(ce_camera_desc, pose) == 8);
static_assert(offsetof(ce_camera_desc, view) == 48);
static_assert(offsetof(ce_camera_desc, projection) == 60);

int main() {
    return 0;
}
