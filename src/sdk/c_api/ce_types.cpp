#include <CoronaEngineC.h>

#include <cstring>

namespace {

template <class T>
void stamp_header(T& value) {
    value.header.size = static_cast<uint32_t>(sizeof(T));
    value.header.version = CE_STRUCT_VERSION;
}

}  // namespace

void ce_engine_desc_default(ce_engine_desc* desc) {
    if (desc == nullptr) return;
    std::memset(desc, 0, sizeof(*desc));
    stamp_header(*desc);
    desc->systems = CE_SYSTEMS_SCENE;
    desc->tick_rate = 120;
}

void ce_scene_desc_default(ce_scene_desc* desc) {
    if (desc == nullptr) return;
    std::memset(desc, 0, sizeof(*desc));
    stamp_header(*desc);
    desc->name = "";
}

void ce_geometry_desc_default(ce_geometry_desc* desc) {
    if (desc == nullptr) return;
    std::memset(desc, 0, sizeof(*desc));
    stamp_header(*desc);
    desc->model = "";
    desc->scale = 1.0f;
}

void ce_actor_desc_default(ce_actor_desc* desc) {
    if (desc == nullptr) return;
    std::memset(desc, 0, sizeof(*desc));
    stamp_header(*desc);
    desc->name = "";
    desc->guid = "";
    desc->transform.scale = ce_vec3{1.0f, 1.0f, 1.0f};
    desc->visible = 1;
    desc->has_geometry = 0;
    ce_geometry_desc_default(&desc->geometry);
}

void ce_camera_desc_default(ce_camera_desc* desc) {
    if (desc == nullptr) return;
    std::memset(desc, 0, sizeof(*desc));
    stamp_header(*desc);
    desc->pose.forward = ce_vec3{0.0f, 0.0f, 1.0f};
    desc->pose.world_up = ce_vec3{0.0f, 1.0f, 0.0f};
    desc->pose.fov = 45.0f;
    desc->view.width = 960;
    desc->view.height = 540;
    desc->projection.near_plane = 0.1f;
    desc->projection.far_plane = 1000.0f;
}
