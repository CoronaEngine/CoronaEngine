#include <core/shared_data_hub.h>
#include <ecs/structural_commands.h>
#include <systems/geometry/geometry_system.h>

// Exercise the real spatial queries with no camera, mesh upload or GPU dependency.
static bool check_spatial_updates() {
    using namespace Corona;
    Systems::GeometrySystem geometry;
    Ecs::CreateActorBundlePayload payload{};
    payload.handles = std::make_shared<Ecs::ActorBundleHandles>();
    const auto handles = payload.handles;
    payload.create_mechanics = true;
    payload.model_source.path_utf8 = "static.mesh";
    payload.geometry.model_node_bounds = std::array<float, 6>{-1, -1, -1, 1, 1, 1};
    const auto actor = Ecs::create_actor_bundle_entity(std::move(payload));
    const auto scene = Ecs::create_scene_entity(Ecs::CreateScenePayload{});
    find_scene(scene)->actor_handles.push_back(actor);
    geometry.set_distance_config(scene, 80, 50, false);
    const auto at = [&](float x) {
        return geometry.query_sphere(scene, ktm::fvec3{x, 0.f, 0.f}, 0.25f);
    };
    geometry.update();
    if (at(0) != std::vector<std::uintptr_t>{actor}) return false;
    geometry.update();
    if (geometry.stats(scene).last_rebuild_ms != 0 || at(0).size() != 1) return false;
    find_transform(handles->transform)->position.x = 10.f;
    geometry.update();
    if (!at(0).empty() || at(10) != std::vector<std::uintptr_t>{actor}) return false;
    find_scene(scene)->actor_handles.clear();
    geometry.update();
    return at(10).empty() && geometry.stats(scene).octree_entries == 0;
}

int main() {
    auto& hub = Corona::SharedDataHub::instance();
    const auto first = Corona::Ecs::create_geometry_entity(Corona::Ecs::CreateGeometryPayload{});
    const auto second = Corona::Ecs::create_geometry_entity(Corona::Ecs::CreateGeometryPayload{});
    hub.publish_geometry_scene_snapshot();
    if (!hub.geometry_scene_row(first) || !hub.geometry_scene_row(second)) return 1;
    const auto before = hub.geometry_scene_row(first);
    hub.publish_geometry_scene_snapshot();
    if (hub.geometry_scene_row(first)->nodes != before->nodes) return 2;
    auto* geometry = Corona::find_geometry(first);
    geometry->collision_model_id = 42;
    ++geometry->ik_chains_revision;
    hub.publish_geometry_scene_snapshot();
    const auto after = hub.geometry_scene_row(first);
    if (after->collision_model_id != 42 || before->collision_model_id == 42 ||
        after->ik_chains == before->ik_chains || after->nodes != before->nodes) return 3;

    Corona::Ecs::destroy(first);
    hub.publish_geometry_scene_snapshot();
    const bool valid = !hub.geometry_scene_row(first) && hub.geometry_scene_row(second);
    Corona::Ecs::destroy(second);
    hub.publish_geometry_scene_snapshot();
    if (!valid || hub.geometry_scene_row(second)) return 4;
    return check_spatial_updates() ? 0 : 5;
}
