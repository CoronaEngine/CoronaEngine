#include <corona/shared_data_hub.h>
#include <corona/ecs/structural_commands.h>

int main() {
    auto& hub = Corona::SharedDataHub::instance();
    const auto first = Corona::Ecs::create_geometry_entity(Corona::Ecs::CreateGeometryPayload{});
    const auto second = Corona::Ecs::create_geometry_entity(Corona::Ecs::CreateGeometryPayload{});
    hub.publish_geometry_scene_snapshot();
    if (!hub.geometry_scene_row(first) || !hub.geometry_scene_row(second)) return 1;

    Corona::Ecs::destroy(first);
    hub.publish_geometry_scene_snapshot();
    const bool valid = !hub.geometry_scene_row(first) && hub.geometry_scene_row(second);
    Corona::Ecs::destroy(second);
    return valid ? 0 : 1;
}