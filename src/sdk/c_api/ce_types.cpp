#include <CoronaEngineC.h>

#include <cstddef>
#include <cstring>

namespace {

template <class T>
void copy_initialized(T* dest, T& full, std::size_t size) {
    std::size_t bytes = size < sizeof(T) ? size : sizeof(T);
    if (bytes < sizeof(ce_header)) return;
    full.header.size = static_cast<uint32_t>(bytes);
    std::memcpy(dest, &full, bytes);
}

}  // namespace

void ce_engine_desc_default(ce_engine_desc* desc, size_t size) {
    if (desc == nullptr) return;
    ce_engine_desc full{};
    full.header.version = CE_STRUCT_VERSION;
    full.systems = CE_SYSTEMS_SCENE;
    full.tick_rate = 120;
    copy_initialized(desc, full, size);
}

void ce_scene_desc_default(ce_scene_desc* desc, size_t size) {
    if (desc == nullptr) return;
    ce_scene_desc full{};
    full.header.version = CE_STRUCT_VERSION;
    full.name = "";
    copy_initialized(desc, full, size);
}

void ce_geometry_desc_default(ce_geometry_desc* desc, size_t size) {
    if (desc == nullptr) return;
    ce_geometry_desc full{};
    full.header.version = CE_STRUCT_VERSION;
    full.model = "";
    full.scale = 1.0f;
    copy_initialized(desc, full, size);
}

void ce_actor_desc_default(ce_actor_desc* desc, size_t size) {
    if (desc == nullptr) return;
    ce_actor_desc full{};
    full.header.version = CE_STRUCT_VERSION;
    full.name = "";
    full.guid = "";
    full.transform.scale = ce_vec3{1.0f, 1.0f, 1.0f};
    full.visible = 1;
    full.has_geometry = 0;
    ce_geometry_desc_default(&full.geometry, sizeof full.geometry);
    full.has_mechanics = 0;
    ce_mechanics_desc_default(&full.mechanics, sizeof full.mechanics);
    full.materials = nullptr;
    full.material_count = 0;
    full.has_appearance = 0;
    ce_principled_desc_default(&full.appearance);
    copy_initialized(desc, full, size);
}

void ce_mechanics_desc_default(ce_mechanics_desc* desc, size_t size) {
    if (desc == nullptr) return;
    ce_mechanics_desc full{};
    full.header.version = CE_STRUCT_VERSION;
    full.body = CE_BODY_DYNAMIC;
    full.mass = 1.0f;
    full.restitution = 0.8f;
    full.damping = 0.99f;
    copy_initialized(desc, full, size);
}

void ce_mechanics_state_default(ce_mechanics_state* state) {
    if (state == nullptr) return;
    *state = ce_mechanics_state{};
    state->body = CE_BODY_DYNAMIC;
    state->mass = 1.0f;
    state->restitution = 0.8f;
    state->damping = 0.99f;
}

void ce_move_input_default(ce_move_input* input) {
    if (input == nullptr) return;
    *input = ce_move_input{};
    input->dt = 1.0f / 60.0f;
}

void ce_environment_desc_default(ce_environment_desc* desc, size_t size) {
    if (desc == nullptr) return;
    ce_environment_desc full{};
    full.header.version = CE_STRUCT_VERSION;
    full.sun_direction = ce_vec3{0.0f, 1.0f, 0.0f};
    full.sun_intensity = 200.0f;
    full.sky_intensity = 300.0f;
    full.gravity = ce_vec3{0.0f, -9.8f, 0.0f};
    full.floor_y = 0.0f;
    full.floor_restitution = 0.6f;
    full.fixed_dt = 1.0f / 60.0f;
    copy_initialized(desc, full, size);
}

void ce_mat4_identity(ce_mat4* matrix) {
    if (matrix == nullptr) return;
    *matrix = ce_mat4{};
    matrix->m[0] = 1.0f;
    matrix->m[5] = 1.0f;
    matrix->m[10] = 1.0f;
    matrix->m[15] = 1.0f;
}

void ce_vision_settings_default(ce_vision_settings* settings) {
    if (settings == nullptr) return;
    *settings = ce_vision_settings{};
    settings->render_mode = "path_tracing";
    settings->denoiser = "scene";
    settings->denoise = 0;
}

void ce_sound_desc_default(ce_sound_desc* desc, size_t size) {
    if (desc == nullptr) return;
    ce_sound_desc full{};
    full.header.version = CE_STRUCT_VERSION;
    full.path = "";
    full.volume = 1.0f;
    full.loop = 0;
    full.source = ce_actor{0};
    copy_initialized(desc, full, size);
}

void ce_screenshot_desc_default(ce_screenshot_desc* desc, size_t size) {
    if (desc == nullptr) return;
    ce_screenshot_desc full{};
    full.header.version = CE_STRUCT_VERSION;
    full.path = "";
    full.camera = ce_camera{0};
    full.timings_path = "";
    copy_initialized(desc, full, size);
}

void ce_material_texture_default(ce_material_texture* texture) {
    if (texture == nullptr) return;
    *texture = ce_material_texture{};
    texture->path = "";
    texture->encoding = "srgb";
    texture->has_resource_id = 0;
    texture->uv[0] = 1.0f;
    texture->uv[4] = 1.0f;
    texture->uv[8] = 1.0f;
    texture->wrap = "repeat";
    texture->filter = "bilinear";
}

void ce_material_slot_default(ce_material_slot* slot) {
    if (slot == nullptr) return;
    *slot = ce_material_slot{};
    slot->has_constant = 0;
    slot->has_texture = 0;
    slot->texture_sqrt = 0;
    ce_material_texture_default(&slot->texture);
}

void ce_principled_desc_default(ce_principled_desc* desc) {
    if (desc == nullptr) return;
    *desc = ce_principled_desc{};
    desc->material = "*";
    desc->has_index = 0;
    ce_material_slot_default(&desc->base_color);
    ce_material_slot_default(&desc->roughness);
    ce_material_slot_default(&desc->metallic);
    ce_material_slot_default(&desc->transmission);
    ce_material_slot_default(&desc->coat);
    ce_material_slot_default(&desc->coat_roughness);
    desc->has_normal = 0;
    ce_material_texture_default(&desc->normal);
    desc->has_emission = 0;
    ce_material_slot_default(&desc->emission);
    desc->two_sided = 0;
}

void ce_material_override_default(ce_material_override* desc) {
    if (desc == nullptr) return;
    *desc = ce_material_override{};
    desc->name = "*";
}

void ce_camera_desc_default(ce_camera_desc* desc, size_t size) {
    if (desc == nullptr) return;
    ce_camera_desc full{};
    full.header.version = CE_STRUCT_VERSION;
    full.pose.forward = ce_vec3{0.0f, 0.0f, 1.0f};
    full.pose.world_up = ce_vec3{0.0f, 1.0f, 0.0f};
    full.pose.fov = 45.0f;
    full.view.width = 960;
    full.view.height = 540;
    full.projection.near_plane = 0.1f;
    full.projection.far_plane = 1000.0f;
    copy_initialized(desc, full, size);
}
