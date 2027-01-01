// ============================================================================
// 场景成员关系契约（P0 职责收敛）
//
// 唯一权威：Ecs::SceneMember + 场景实体的 Children（actor 与 camera 共用）。
// 派生缓存：SceneDevice::actor_handles / camera_handles，只由边界重建函数写。
//
// 覆盖：
//   1. AddActor/AddCamera 后缓存与关系一致（种类、顺序、active camera）
//   2. Remove/Clear 只摘关系，重建后缓存同步
//   3. 重复加入幂等，不产生重复项
//   4. 跨场景移动时旧场景缓存同样被重建
// ============================================================================
#include <ecs/access.h>
#include <ecs/actor_world.h>
#include <ecs/structural_commands.h>
#include <core/shared_data_hub.h>
#include <systems/geometry/scene_commands.h>

#include <cstdio>
#include <vector>

namespace {

int g_failures = 0;
void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}
#define CHECK(expr) check((expr), #expr, __LINE__)

using Corona::Ecs::ActorWorld;
using Corona::Ecs::SceneMember;
using Corona::Ecs::SceneMemberKind;
using Corona::Ecs::World;

void settle() { (void)Corona::apply_pending_scene_commands(); }

Corona::EntityId add_actor(Corona::EntityId scene, Corona::EntityId actor) {
    CHECK(Corona::push_scene_command(scene, Corona::SceneCommandKind::AddActor, actor));
    settle();
    return actor;
}

Corona::EntityId add_camera(Corona::EntityId scene, Corona::EntityId camera) {
    CHECK(Corona::push_scene_command(scene, Corona::SceneCommandKind::AddCamera, camera));
    settle();
    return camera;
}

/// 关系投影：缓存必须与 SceneMember 查询结果逐项一致。
bool cache_matches_relation(Corona::EntityId scene_handle) {
    const auto* scene = Corona::Ecs::try_get<Corona::SceneDevice>(scene_handle);
    if (scene == nullptr) return false;
    const auto scene_entity = ActorWorld::instance().find(scene_handle);
    if (scene_entity == Corona::Ecs::kNullEntity) return false;

    std::vector<Corona::EntityId> actors;
    for (const auto entity : ActorWorld::instance().actors_in_scene(scene_entity)) {
        actors.push_back(ActorWorld::instance().handle_of(entity));
    }
    std::vector<Corona::EntityId> cameras;
    for (const auto entity : ActorWorld::instance().cameras_in_scene(scene_entity)) {
        cameras.push_back(ActorWorld::instance().handle_of(entity));
    }
    return scene->actor_handles == actors && scene->camera_handles == cameras;
}

const SceneMember* member_of(const Corona::EntityId handle) {
    const auto entity = ActorWorld::instance().find(handle);
    if (entity == Corona::Ecs::kNullEntity) return nullptr;
    return World::instance().try_get<SceneMember>(entity);
}

void test_profile_transform_resolution() {
    using namespace Corona;
    auto& hub = SharedDataHub::instance();
    const auto actor = Ecs::create_actor_entity({});
    CHECK(hub.resolve_actor_geometry_handles(actor).empty());

    const auto root = Ecs::create_transform_entity({});
    const auto independent = Ecs::create_transform_entity({});
    const auto add_geometry = [](EntityId transform) {
        Ecs::CreateGeometryPayload payload{};
        payload.geometry.transform_handle = transform;
        return Ecs::create_geometry_entity(std::move(payload));
    };
    const auto first = add_geometry(root);
    const auto second = add_geometry(root);
    const auto third = add_geometry(independent);
    auto& profiles = find_profiles(actor)->handles;
    for (auto geometry : {first, first, second, third}) {
        Ecs::CreateProfilePayload payload{};
        payload.profile.geometry_handle = geometry;
        profiles.push_back(Ecs::create_profile_entity(std::move(payload)));
    }

    const auto geometries = hub.resolve_actor_geometry_handles(actor);
    CHECK((geometries == std::vector<EntityId>{first, second, third}));
    find_transform(root)->position.x = 11.0f;
    CHECK(find_transform(find_geometry(first)->transform_handle)->position.x == 11.0f);
    CHECK(find_transform(find_geometry(second)->transform_handle)->position.x == 11.0f);
    CHECK(find_transform(find_geometry(third)->transform_handle)->position.x == 0.0f);

    for (auto profile : profiles) Ecs::destroy(profile);
    for (auto handle : {actor, first, second, third, root, independent}) Ecs::destroy(handle);
}

}  // namespace

int main() {
    using namespace Corona;
    test_profile_transform_resolution();

    const auto scene_handle = Ecs::create_scene_entity(Ecs::CreateScenePayload{});
    const auto other_scene = Ecs::create_scene_entity(Ecs::CreateScenePayload{});
    const auto actor_a = Ecs::create_actor_entity(Ecs::CreateActorPayload{});
    const auto actor_b = Ecs::create_actor_entity(Ecs::CreateActorPayload{});
    const auto camera = Ecs::create_camera_entity(Ecs::CreateCameraPayload{});

    auto* scene = Ecs::try_get<SceneDevice>(scene_handle);
    auto* other = Ecs::try_get<SceneDevice>(other_scene);
    CHECK(scene != nullptr && other != nullptr);
    if (scene == nullptr || other == nullptr) return 1;

    // ---- add actor / camera -------------------------------------------------------
    add_actor(scene_handle, actor_a);
    add_actor(scene_handle, actor_b);
    CHECK((scene->actor_handles == std::vector<EntityId>{actor_a, actor_b}));
    CHECK(scene->camera_handles.empty());
    CHECK(cache_matches_relation(scene_handle));
    const auto* member_a = member_of(actor_a);
    CHECK(member_a != nullptr && member_a->kind == SceneMemberKind::Actor);
    CHECK(member_a != nullptr && member_a->order == 0);

    add_camera(scene_handle, camera);
    CHECK((scene->camera_handles == std::vector<EntityId>{camera}));
    CHECK((scene->actor_handles == std::vector<EntityId>{actor_a, actor_b}));
    CHECK(scene->active_camera_handle == camera);
    CHECK(cache_matches_relation(scene_handle));
    const auto* member_cam = member_of(camera);
    CHECK(member_cam != nullptr && member_cam->kind == SceneMemberKind::Camera);

    // ---- duplicate add is idempotent ---------------------------------------------
    add_actor(scene_handle, actor_a);
    CHECK((scene->actor_handles == std::vector<EntityId>{actor_a, actor_b}));
    CHECK(cache_matches_relation(scene_handle));

    // ---- remove keeps the entity, only drops membership --------------------------
    CHECK(Corona::push_scene_command(scene_handle, SceneCommandKind::RemoveActor, actor_a));
    settle();
    CHECK((scene->actor_handles == std::vector<EntityId>{actor_b}));
    CHECK(member_of(actor_a) == nullptr);
    CHECK(member_of(actor_b) != nullptr);
    CHECK(cache_matches_relation(scene_handle));

    // ---- cross-scene move rebuilds the old scene's cache too ---------------------
    add_actor(scene_handle, actor_a);
    add_actor(other_scene, actor_a);
    CHECK(scene->actor_handles == std::vector<EntityId>{actor_b});
    CHECK((other->actor_handles == std::vector<EntityId>{actor_a}));
    CHECK(cache_matches_relation(scene_handle));
    CHECK(cache_matches_relation(other_scene));
    CHECK(member_of(actor_a)->scene == ActorWorld::instance().find(other_scene));

    // ---- clear: actors only, camera survives -------------------------------------
    CHECK(Corona::push_scene_command(other_scene, SceneCommandKind::ClearActors, 0));
    settle();
    CHECK(other->actor_handles.empty());
    add_camera(other_scene, camera);
    CHECK((other->camera_handles == std::vector<EntityId>{camera}));
    CHECK(Corona::push_scene_command(other_scene, SceneCommandKind::ClearCameras, 0));
    settle();
    CHECK(other->camera_handles.empty());
    CHECK(other->active_camera_handle == 0);
    CHECK(cache_matches_relation(other_scene));

    // ---- bundle hook: creation and membership in one boundary -------------------
    // The hook runs inside the bundle apply, so the AddActor command is queued before the
    // boundary's scene drain. In this single-threaded fixture the structural apply is inline;
    // the real DAG applies structural commands and then scene commands in the same tick.
    const auto transform_count = [] { return Ecs::view<ModelTransform>().size(); };
    const auto baseline = transform_count();
    Corona::Ecs::CreateActorBundlePayload bundle{};
    bundle.transform.position.x = 7.0f;
    bundle.transform.euler_rotation.y = 0.25f;
    bundle.transform.scale.z = 2.0f;
    bundle.transform.affine_basis[1][0] = 0.5f;
    bundle.after_create = [scene_handle](Corona::EntityId actor) {
        return Corona::push_scene_command(scene_handle, Corona::SceneCommandKind::AddActor, actor);
    };
    auto& queue = Corona::SceneCommandChannel::instance().commands();
    std::vector<Corona::SceneCommand> filler(queue.capacity() - queue.size());
    CHECK(queue.push_batch(filler));
    const auto rejected = Corona::Ecs::request_create_actor_bundle(bundle);
    CHECK(rejected.actor == 0 && rejected.follow_up_rejected);
    CHECK(transform_count() == baseline);
    queue.clear();

    // One free slot cannot accept two actors. Neither entity nor a prefix may survive.
    filler.resize(queue.capacity() - 1);
    CHECK(queue.push_batch(filler));
    bool batch_rejected = false;
    const auto failed = Ecs::request_create_actor_batch(
        std::vector<Ecs::CreateActorBundlePayload>(2),
        [&](const auto& handles) {
            std::vector<SceneCommand> commands;
            for (const auto& entry : handles) {
                commands.push_back({scene_handle, SceneCommandKind::AddActor, entry.actor});
            }
            return queue.push_batch(commands);
        }, &batch_rejected);
    CHECK(failed.empty() && batch_rejected);
    CHECK(queue.size() == filler.size());
    CHECK(transform_count() == baseline);
    queue.clear();
    const auto created = Corona::Ecs::request_create_actor_bundle(std::move(bundle));
    CHECK(created.actor != 0);
    const auto initial = SharedDataHub::instance().transform_view(created.transform);
    CHECK(!SharedDataHub::instance().transform_row(created.transform));
    CHECK(initial && initial->position.x == 7.0f && initial->scale.z == 2.0f);
    CHECK(initial && initial->euler_rotation.y == 0.25f && initial->affine_basis[1][0] == 0.5f);
    CHECK(SharedDataHub::instance().resolve_actor_geometry_handles(created.actor) ==
          std::vector<EntityId>{created.geometry});
    CHECK((scene->actor_handles == std::vector<Corona::EntityId>{actor_b}));
    settle();
    CHECK((scene->actor_handles == std::vector<Corona::EntityId>{actor_b, created.actor}));
    CHECK(cache_matches_relation(scene_handle));

    // Only the bundle owns a transform. Membership changes must preserve the same pose.
    const auto relation = ActorWorld::instance().find(created.actor);
    CHECK(relation != Ecs::kNullEntity);
    CHECK(World::instance().try_get<ModelTransform>(relation) == nullptr);
    const auto check_pose = [&] {
        CHECK(transform_count() == baseline + 1);
        CHECK(Ecs::get<GeometryDevice>(created.geometry).transform_handle == created.transform);
        auto& hub = SharedDataHub::instance();
        hub.publish_transform_snapshot();
        CHECK(!hub.transform_row(Ecs::to_handle(relation)));
        const auto row = hub.transform_row(created.transform);
        CHECK(row && row->position.x == 7.0f && row->euler_rotation.y == 0.25f);
        CHECK(row && row->scale.z == 2.0f && row->affine_basis[1][0] == 0.5f);
    };
    check_pose();
    add_actor(scene_handle, created.actor);
    CHECK(Corona::push_scene_command(scene_handle, SceneCommandKind::RemoveActor, created.actor));
    settle();
    check_pose();
    add_actor(other_scene, created.actor);
    add_actor(scene_handle, created.actor);
    CHECK(ActorWorld::instance().find(created.actor) == relation);
    check_pose();

    // ---- destroy commands retire the relation entities (device lifetime is separate) -----
    CHECK(Corona::push_scene_command(scene_handle, SceneCommandKind::DestroyActor, actor_b));
    settle();
    CHECK((scene->actor_handles == std::vector<Corona::EntityId>{created.actor}));
    CHECK(ActorWorld::instance().find(actor_b) == Corona::Ecs::kNullEntity);
    CHECK(cache_matches_relation(scene_handle));

    CHECK(Corona::push_scene_command(other_scene, SceneCommandKind::DestroyCamera, camera));
    settle();
    CHECK(ActorWorld::instance().find(camera) == Corona::Ecs::kNullEntity);

    CHECK(Corona::push_scene_command(other_scene, SceneCommandKind::DestroyScene, 0));
    settle();
    CHECK(ActorWorld::instance().find(other_scene) == Corona::Ecs::kNullEntity);
    CHECK(other->actor_handles.empty());
    CHECK(other->camera_handles.empty());

    // ---- cleanup ------------------------------------------------------------------
    CHECK(Corona::push_scene_command(scene_handle, SceneCommandKind::ClearActors, 0));
    settle();
    Ecs::ActorWorld::instance().destroy_actor(ActorWorld::instance().find(actor_b));
    Ecs::ActorWorld::instance().destroy_actor(ActorWorld::instance().find(actor_a));
    Ecs::ActorWorld::instance().destroy_actor(ActorWorld::instance().find(camera));
    Ecs::ActorWorld::instance().destroy_actor(ActorWorld::instance().find(created.actor));
    for (const auto handle : {actor_a, actor_b, camera, created.actor, created.profile,
                              created.optics, created.acoustics, created.geometry,
                              created.mechanics, created.transform, created.model_resource}) {
        if (handle != 0) Ecs::destroy(handle);  // device entity, distinct from the relation entity
    }
    for (const auto handle : {scene_handle, other_scene}) {
        const auto entity = Ecs::ActorWorld::instance().find(handle);
        if (entity != Ecs::kNullEntity) World::instance().destroy(entity);
        Ecs::destroy(handle);
    }

    if (g_failures == 0) std::printf("SceneMembershipTests: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
