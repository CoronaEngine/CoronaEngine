#include <CoronaEngineC.h>

#include <cstddef>
#include <cstring>

namespace {

template <class T>
void copy_initialized(T* dest, T& full, std::size_t size) {
    std::size_t bytes = size < sizeof(T) ? size : sizeof(T);
    if (bytes < sizeof(struct_header)) return;
    full.header.size = static_cast<uint32_t>(bytes);
    std::memcpy(dest, &full, bytes);
}

}  // namespace

void engine_desc_default(engine_desc* desc, size_t size) {
    if (desc == nullptr) return;
    engine_desc full{};
    full.header.version = STRUCT_VERSION;
    full.systems = SYSTEMS_SCENE;
    full.tick_rate = 120;
    copy_initialized(desc, full, size);
}

void scene_desc_default(scene_desc* desc, size_t size) {
    if (desc == nullptr) return;
    scene_desc full{};
    full.header.version = STRUCT_VERSION;
    full.name = "";
    copy_initialized(desc, full, size);
}

void geometry_desc_default(geometry_desc* desc, size_t size) {
    if (desc == nullptr) return;
    geometry_desc full{};
    full.header.version = STRUCT_VERSION;
    full.model = "";
    full.scale = 1.0f;
    copy_initialized(desc, full, size);
}

void actor_desc_default(actor_desc* desc, size_t size) {
    if (desc == nullptr) return;
    actor_desc full{};
    full.header.version = STRUCT_VERSION;
    full.name = "";
    full.guid = "";
    full.transform.scale = vec3{1.0f, 1.0f, 1.0f};
    full.visible = 1;
    full.has_geometry = 0;
    geometry_desc_default(&full.geometry, sizeof full.geometry);
    full.has_mechanics = 0;
    mechanics_desc_default(&full.mechanics, sizeof full.mechanics);
    full.materials = nullptr;
    full.material_count = 0;
    full.has_appearance = 0;
    principled_desc_default(&full.appearance);
    copy_initialized(desc, full, size);
}

void mechanics_desc_default(mechanics_desc* desc, size_t size) {
    if (desc == nullptr) return;
    mechanics_desc full{};
    full.header.version = STRUCT_VERSION;
    full.body = BODY_DYNAMIC;
    full.mass = 1.0f;
    full.restitution = 0.8f;
    full.damping = 0.99f;
    copy_initialized(desc, full, size);
}

void mechanics_state_default(mechanics_state* state) {
    if (state == nullptr) return;
    *state = mechanics_state{};
    state->body = BODY_DYNAMIC;
    state->mass = 1.0f;
    state->restitution = 0.8f;
    state->damping = 0.99f;
}

void move_input_default(move_input* input) {
    if (input == nullptr) return;
    *input = move_input{};
    input->dt = 1.0f / 60.0f;
}

void environment_desc_default(environment_desc* desc, size_t size) {
    if (desc == nullptr) return;
    environment_desc full{};
    full.header.version = STRUCT_VERSION;
    full.sun_direction = vec3{0.0f, 1.0f, 0.0f};
    full.sun_intensity = 200.0f;
    full.sky_intensity = 300.0f;
    full.gravity = vec3{0.0f, -9.8f, 0.0f};
    full.floor_y = 0.0f;
    full.floor_restitution = 0.6f;
    full.fixed_dt = 1.0f / 60.0f;
    copy_initialized(desc, full, size);
}

void mat4_identity(mat4* matrix) {
    if (matrix == nullptr) return;
    *matrix = mat4{};
    matrix->m[0] = 1.0f;
    matrix->m[5] = 1.0f;
    matrix->m[10] = 1.0f;
    matrix->m[15] = 1.0f;
}

void vision_settings_default(vision_settings* settings) {
    if (settings == nullptr) return;
    *settings = vision_settings{};
    settings->render_mode = "path_tracing";
    settings->denoiser = "scene";
    settings->denoise = 0;
}

void sound_desc_default(sound_desc* desc, size_t size) {
    if (desc == nullptr) return;
    sound_desc full{};
    full.header.version = STRUCT_VERSION;
    full.path = "";
    full.volume = 1.0f;
    full.loop = 0;
    full.source = actor_handle{0};
    copy_initialized(desc, full, size);
}

void screenshot_desc_default(screenshot_desc* desc, size_t size) {
    if (desc == nullptr) return;
    screenshot_desc full{};
    full.header.version = STRUCT_VERSION;
    full.path = "";
    full.camera = camera_handle{0};
    full.timings_path = "";
    copy_initialized(desc, full, size);
}

void material_texture_default(material_texture* texture) {
    if (texture == nullptr) return;
    *texture = material_texture{};
    texture->path = "";
    texture->encoding = "srgb";
    texture->has_resource_id = 0;
    texture->uv[0] = 1.0f;
    texture->uv[4] = 1.0f;
    texture->uv[8] = 1.0f;
    texture->wrap = "repeat";
    texture->filter = "bilinear";
}

void material_slot_default(material_slot* slot) {
    if (slot == nullptr) return;
    *slot = material_slot{};
    slot->has_constant = 0;
    slot->has_texture = 0;
    slot->texture_sqrt = 0;
    material_texture_default(&slot->texture);
}

void principled_desc_default(principled_desc* desc) {
    if (desc == nullptr) return;
    *desc = principled_desc{};
    desc->material = "*";
    desc->has_index = 0;
    material_slot_default(&desc->base_color);
    material_slot_default(&desc->roughness);
    material_slot_default(&desc->metallic);
    material_slot_default(&desc->transmission);
    material_slot_default(&desc->coat);
    material_slot_default(&desc->coat_roughness);
    desc->has_normal = 0;
    material_texture_default(&desc->normal);
    desc->has_emission = 0;
    material_slot_default(&desc->emission);
    desc->two_sided = 0;
}

void material_override_default(material_override* desc) {
    if (desc == nullptr) return;
    *desc = material_override{};
    desc->name = "*";
}

void camera_desc_default(camera_desc* desc, size_t size) {
    if (desc == nullptr) return;
    camera_desc full{};
    full.header.version = STRUCT_VERSION;
    full.pose.forward = vec3{0.0f, 0.0f, 1.0f};
    full.pose.world_up = vec3{0.0f, 1.0f, 0.0f};
    full.pose.fov = 45.0f;
    full.view.width = 960;
    full.view.height = 540;
    full.projection.near_plane = 0.1f;
    full.projection.far_plane = 1000.0f;
    copy_initialized(desc, full, size);
}
