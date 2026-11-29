#include <corona/shared_data_hub.h>

int main() {
    auto& hub = Corona::SharedDataHub::instance();
    const auto first = hub.create_geometry();
    const auto second = hub.create_geometry();
    hub.publish_geometry_scene_snapshot();
    const auto snapshot = hub.geometry_scene_snapshot();
    if (!snapshot || snapshot->rows.size() != 2 || !hub.geometry_scene_row(first) ||
        !hub.geometry_scene_row(second)) return 1;

    hub.destroy_geometry(first);
    hub.publish_geometry_scene_snapshot();
    const bool valid = !hub.geometry_scene_row(first) && hub.geometry_scene_row(second) &&
                       snapshot->rows.size() == 2;
    hub.destroy_geometry(second);
    return valid ? 0 : 1;
}
