/**
 * @file test_interaction_boundary.cpp
 * @brief SharedDataHub 跨线程交互边界契约测试（命令 + 快照）
 *
 * 这是第一个链接 CoronaEngine 的测试目标：SharedDataHub 的命令/快照语义
 * 只有在引擎库里才能被真正执行，P0 的 kernel 测试覆盖不到。
 *
 * 覆盖：
 * - 相机：播种快照、已提交值与待提交值分离、LatestWins 合并、释放后摘行
 * - 变换：命令叠加、快照发布、按 transform_handle 合并、销毁时丢弃待处理命令
 */

#include <ecs/structural_commands.h>
#include <core/shared_data_hub.h>
#include <core/runtime_support.h>
#include <systems/network/sync_boundary.h>
#include <systems/mechanics/mechanics_commands.h>
#include <systems/mechanics/mechanics_structural_commands.h>
#include <systems/optics/optics_commands.h>
#include <systems/optics/environment_commands.h>
#include <systems/acoustics/acoustics_commands.h>
#include <systems/acoustics/acoustics_system.h>

#include <cstdio>
#include <cstdint>
#include <thread>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check_impl(bool ok, const char* text, const char* file, int line) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "  [FAIL] %s:%d: %s\n", file, line, text);
    }
}

#define CHECK(cond) check_impl((cond), #cond, __FILE__, __LINE__)

using Corona::SharedDataHub;

ktm::fvec3 vec3(float x, float y, float z) {
    ktm::fvec3 v;
    v.x = x;
    v.y = y;
    v.z = z;
    return v;
}

void test_camera_seed_and_committed_read() {
    auto& hub = SharedDataHub::instance();
    const auto handle = Corona::Ecs::create_camera_entity(Corona::Ecs::CreateCameraPayload{});
    CHECK(handle != 0);

    {
        auto camera = Corona::find_camera(handle);
        camera->position = vec3(1.0f, 2.0f, 3.0f);
        camera->fov = 61.0f;
        camera->width = 800;
        camera->height = 600;
    }

    CHECK(!hub.camera_row(handle).has_value());

    // The seeder takes the device value; these fixtures are single-threaded, so reading it back
    // through find_camera is fine here (production code passes the create payload instead).
    hub.seed_camera_snapshot(handle, *Corona::find_camera(handle));
    const auto row = hub.camera_row(handle);
    CHECK(row.has_value());
    CHECK(row->position.x == 1.0f && row->position.y == 2.0f && row->position.z == 3.0f);
    CHECK(row->fov == 61.0f);
    CHECK(row->width == 800);
    CHECK(row->height == 600);

    hub.remove_camera_snapshot_row(handle);
    CHECK(!hub.camera_row(handle).has_value());
    Corona::Ecs::destroy(handle);
}

void test_camera_pending_overlay() {
    auto& hub = SharedDataHub::instance();
    const auto handle = Corona::Ecs::create_camera_entity(Corona::Ecs::CreateCameraPayload{});
    {
        auto camera = Corona::find_camera(handle);
        camera->position = vec3(0.0f, 0.0f, 0.0f);
        camera->fov = 45.0f;
        camera->width = 800;
        camera->height = 600;
    }
    hub.seed_camera_snapshot(handle, *Corona::find_camera(handle));

    Corona::CameraMoveCommand move{};
    move.camera_handle = handle;
    move.position = vec3(10.0f, 20.0f, 30.0f);
    move.forward = vec3(0.0f, 0.0f, 1.0f);
    move.world_up = vec3(0.0f, 1.0f, 0.0f);
    move.fov = 70.0f;
    hub.enqueue_camera_move(move);

    CHECK(hub.camera_view(handle).position.x == 10.0f);
    CHECK(hub.camera_view(handle).fov == 70.0f);
    CHECK(hub.camera_row(handle)->position.x == 0.0f);
    CHECK(hub.camera_row(handle)->fov == 45.0f);

    Corona::CameraStateUpdateCommand state{};
    state.camera_handle = handle;
    state.fields = Corona::CameraStateUpdateField::Size;
    state.width = 1024;
    state.height = 768;
    hub.enqueue_camera_state_update(state);
    CHECK(hub.camera_view(handle).width == 1024);
    CHECK(hub.camera_row(handle)->width == 800);

    const auto first = hub.camera_progress();
    for (const auto& incoming : hub.drain_camera_moves()) {
        if (auto camera = Corona::find_camera(incoming.camera_handle)) {
            camera->position = incoming.position;
            camera->forward = incoming.forward;
            camera->world_up = incoming.world_up;
            camera->fov = incoming.fov;
        }
    }
    for (const auto& update : hub.drain_camera_state_updates()) {
        if (auto camera = Corona::find_camera(update.camera_handle)) {
            if (Corona::has_camera_state_field(update.fields,
                                               Corona::CameraStateUpdateField::Size)) {
                camera->width = update.width;
                camera->height = update.height;
            }
        }
    }
    CHECK(hub.camera_view(handle).position.x == 10.0f);
    CHECK(hub.camera_view(handle).width == 1024);
    CHECK(hub.camera_row(handle)->width == 800);
    CHECK(hub.camera_row(handle)->fov == 45.0f);
    // Another producer writes after both drains, before the first publication.
    state.fields = Corona::CameraStateUpdateField::Projection;
    state.near_plane = 0.25f;
    state.far_plane = 500.0f;
    move.position.x = 12.0f;
    std::thread editor([&] {
        hub.enqueue_camera_state_update(state);
        hub.enqueue_camera_move(move);
    });
    editor.join();
    const auto preview = hub.camera_view(handle);
    CHECK(preview.position.x == 12.0f && preview.near_plane == 0.25f);
    CHECK(preview.width == 1024 && preview.height == 768);
    CHECK(hub.camera_row(handle)->width == 800);
    const auto second = hub.camera_progress();
    CHECK(second.moves.submitted() > first.moves.submitted());
    CHECK(second.settings.submitted() > first.settings.submitted());
    CHECK(second.moves.applied() < first.moves.submitted());
    CHECK(second.settings.applied() < first.settings.submitted());
    hub.publish_camera_snapshot();

    const auto published = hub.camera_progress();
    CHECK(published.moves.published() == first.moves.submitted());
    CHECK(published.settings.published() == first.settings.submitted());
    CHECK(hub.camera_view(handle).position.x == 12.0f);
    CHECK(hub.camera_view(handle).far_plane == 500.0f);
    CHECK(hub.camera_row(handle)->position.x == 10.0f);
    CHECK(hub.camera_row(handle)->width == 1024);

    CHECK(hub.drain_camera_state_updates().size() == 1);
    CHECK(hub.drain_camera_moves().size() == 1);
    CHECK(hub.camera_view(handle).near_plane == 0.25f);
    CHECK(hub.camera_view(handle).position.x == 12.0f);
    // Release also cancels any newer edits still queued for the same handle.
    move.position.x = 15.0f;
    hub.enqueue_camera_move(move);
    hub.enqueue_camera_release({.camera_handle = handle});
    CHECK(hub.drain_camera_moves().empty());
    CHECK(hub.drain_camera_releases().size() == 1);
    CHECK(hub.camera_view(handle).position.x == 10.0f);
    CHECK(hub.camera_view(handle).far_plane == hub.camera_row(handle)->far_plane);
    hub.remove_camera_snapshot_row(handle);
    Corona::Ecs::destroy(handle);
}

void test_camera_move_coalescing() {
    auto& hub = SharedDataHub::instance();
    const auto handle = Corona::Ecs::create_camera_entity(Corona::Ecs::CreateCameraPayload{});

    for (int i = 0; i < 5; ++i) {
        Corona::CameraMoveCommand move{};
        move.camera_handle = handle;
        move.position = vec3(static_cast<float>(i), 0.0f, 0.0f);
        move.fov = 45.0f;
        hub.enqueue_camera_move(move);
    }
    CHECK(hub.camera_view(handle).position.x == 4.0f);

    const auto moves = hub.drain_camera_moves();
    CHECK(moves.size() == 1);
    CHECK(moves[0].position.x == 4.0f);

    // 出队顺序 = 各 key 最后一次提交的顺序（与线程调度无关）
    const auto other = Corona::Ecs::create_camera_entity(Corona::Ecs::CreateCameraPayload{});
    auto push_move = [&hub](std::uintptr_t camera, float x) {
        Corona::CameraMoveCommand move{};
        move.camera_handle = camera;
        move.position = vec3(x, 0.0f, 0.0f);
        move.fov = 45.0f;
        hub.enqueue_camera_move(move);
    };
    push_move(handle, 10.0f);
    push_move(other, 20.0f);
    push_move(handle, 11.0f);  // 覆盖 handle 的第一条，sequence 变成最后

    const auto ordered = hub.drain_camera_moves();
    CHECK(ordered.size() == 2);
    CHECK(ordered[0].camera_handle == other);
    CHECK(ordered[0].position.x == 20.0f);
    CHECK(ordered[1].camera_handle == handle);
    CHECK(ordered[1].position.x == 11.0f);

    Corona::Ecs::destroy(other);
    Corona::Ecs::destroy(handle);
}

void test_large_camera_batch() {
    SharedDataHub hub;
    constexpr auto count = Corona::Dispatch::Queue<Corona::CameraMoveCommand>::kDefaultCapacity + 1;
    for (EntityId id = 1; id <= count; ++id) {
        Corona::CameraMoveCommand move{};
        move.camera_handle = id;
        move.position.x = static_cast<float>(id);
        hub.enqueue_camera_move(move);
    }
    CHECK(hub.drain_camera_moves().size() == count);
    CHECK(hub.camera_view(1).position.x == 1.0f);
    for (EntityId id = 1; id <= count; ++id) hub.enqueue_camera_release({.camera_handle = id});
    const auto releases = hub.drain_camera_releases();
    CHECK(releases.size() == count && releases.front().camera_handle == 1 &&
          releases.back().camera_handle == count);
    CHECK(hub.camera_view(1).position.x == 0.0f);
}

void test_transform_command_and_snapshot() {
    auto& hub = SharedDataHub::instance();
    const auto handle = Corona::Ecs::create_transform_entity(Corona::Ecs::CreateTransformPayload{});
    CHECK(handle != 0);
    {
        auto transform = Corona::find_transform(handle);
        transform->position = vec3(5.0f, 5.0f, 5.0f);
    }

    CHECK(!hub.transform_row(handle).has_value());
    CHECK(!hub.transform_view(handle).has_value());

    hub.publish_transform_snapshot();
    CHECK(hub.transform_row(handle).has_value());
    CHECK(hub.transform_row(handle)->position.x == 5.0f);

    Corona::TransformUpdateCommand update{};
    update.transform_handle = handle;
    update.fields = Corona::TransformField::Position;
    update.position = vec3(9.0f, 0.0f, 0.0f);
    hub.enqueue_transform_update(update);
    hub.enqueue_transform_update(update);

    CHECK(hub.transform_view(handle)->position.x == 9.0f);
    CHECK(hub.transform_row(handle)->position.x == 5.0f);

    CHECK(hub.apply_pending_transform_updates() == 1);
    CHECK(Corona::find_transform(handle)->position.x == 9.0f);
    CHECK(hub.transform_view(handle)->position.x == 9.0f);
    CHECK(hub.transform_row(handle)->position.x == 5.0f);

    hub.enqueue_transform_update(update);
    hub.clear_transform_updates(handle);
    CHECK(hub.transform_view(handle)->position.x == 5.0f);
    CHECK(hub.apply_pending_transform_updates() == 0);

    // An edit arriving after the cutoff must overlay the current batch, survive
    // its publication, and only be acknowledged by the following snapshot.
    hub.enqueue_transform_update(update);
    const auto first = hub.transform_progress().submitted();
    CHECK(hub.apply_pending_transform_updates() == 1);
    CHECK(hub.transform_progress().applied() == first);
    CHECK(hub.transform_progress().published() < first);
    update.fields = Corona::TransformField::Scale;
    update.scale.z = 3.0f;
    std::thread editor([&] { hub.enqueue_transform_update(update); });
    editor.join();
    const auto second = hub.transform_progress().submitted();
    CHECK(second > first);
    CHECK(hub.transform_view(handle)->position.x == 9.0f);
    CHECK(hub.transform_view(handle)->scale.z == 3.0f);
    CHECK(hub.transform_row(handle)->position.x == 5.0f);
    Corona::find_transform(handle)->position.y = -2.0f;  // simulation
    hub.publish_transform_snapshot();
    CHECK(hub.transform_progress().published() == first);
    CHECK(hub.transform_row(handle)->scale.z == 1.0f);
    CHECK(hub.transform_view(handle)->position.y == -2.0f);
    CHECK(hub.transform_view(handle)->scale.z == 3.0f);
    CHECK(hub.apply_pending_transform_updates() == 1);
    hub.publish_transform_snapshot();
    CHECK(hub.transform_progress().published() == second);
    CHECK(hub.transform_row(handle)->scale.z == 3.0f);
    Corona::Ecs::destroy(handle);
    hub.publish_transform_snapshot();
    CHECK(!hub.transform_view(handle));
}

void test_large_transform_batch() {
    using namespace Corona;
    auto& hub = SharedDataHub::instance();
    std::vector<EntityId> handles;
    // The default LatestWins capacity used to evict the first actor silently.
    constexpr auto count = Dispatch::Queue<TransformUpdateCommand>::kDefaultCapacity + 1;
    for (std::size_t i = 1; i <= count; ++i) {
        TransformUpdateCommand edit{};
        edit.transform_handle = Ecs::create_transform_entity({});
        handles.push_back(edit.transform_handle);
        edit.fields = TransformField::Position;
        edit.position.x = static_cast<float>(i);
        hub.enqueue_transform_update(edit);
    }
    const auto target = hub.transform_progress().submitted();
    CHECK(hub.apply_pending_transform_updates() == count);
    hub.publish_transform_snapshot();
    CHECK(hub.transform_progress().published() == target);
    for (std::size_t i = 0; i < count; ++i) {
        CHECK(find_transform(handles[i])->position.x == static_cast<float>(i + 1));
        Ecs::destroy(handles[i]);
    }
    hub.publish_transform_snapshot();
}

void test_environment_publication_handoff() {
    using namespace Corona;
    auto& channel = EnvironmentCommandChannel::instance();
    const auto handle = Ecs::create_environment_entity(Ecs::CreateEnvironmentPayload{});
    CHECK(handle != 0);
    publish_environment_snapshot();
    const auto before = environment_row(handle);
    CHECK(before.has_value());

    EnvironmentUpdateCommand first{};
    first.environment_handle = handle;
    first.fields = EnvironmentField::FloorY;
    first.floor_y = -4.0f;
    channel.write(first);
    first.fields = EnvironmentField::Exposure | EnvironmentField::SunColor;
    first.exposure = 2.0f;
    first.sun_color = vec3(0.5f, 0.25f, 1.0f);
    channel.write(first);

    const auto target = channel.progress().submitted();
    const auto applying = channel.begin_apply();
    CHECK(applying.size() == 1 && applying[0].exposure == 2.0f);
    CHECK(channel.pending().empty() && !channel.idle());
    std::thread writer([&] {
        EnvironmentUpdateCommand second{};
        second.environment_handle = handle;
        second.fields = EnvironmentField::Exposure;
        second.exposure = 3.0f;
        channel.write(second);
    });
    writer.join();

    const auto preview = environment_view(handle);
    CHECK(preview && preview->floor_y == -4.0f && preview->sun_color.y == 0.25f);
    CHECK(preview && preview->exposure == 3.0f);
    CHECK(before && environment_row(handle)->exposure == before->exposure);
    auto& device = Ecs::get<EnvironmentDevice>(handle);
    device.exposure = 2.0f;
    device.floor_y = -4.0f;
    device.sun_color = first.sun_color;
    publish_environment_snapshot();
    CHECK(!channel.idle());
    CHECK(channel.progress().published() == target);
    CHECK(channel.progress().submitted() > target);
    CHECK(environment_row(handle)->exposure == 2.0f);
    CHECK(environment_view(handle)->exposure == 3.0f);
    CHECK(apply_pending_environment_updates());
    CHECK(channel.idle() && environment_row(handle)->exposure == 3.0f);

    channel.write(first);
    (void)channel.begin_apply();
    Ecs::destroy(handle);
    publish_environment_snapshot();
    CHECK(channel.idle() && !environment_view(handle));
}

void test_mechanics_command_and_snapshot() {
    auto& hub = SharedDataHub::instance();
    auto& channel = Corona::MechanicsCommandChannel::instance();
    channel.clear_pending();

    const auto handle = Corona::Ecs::create_mechanics_entity(Corona::Ecs::CreateMechanicsPayload{});
    CHECK(handle != 0);
    {
        auto device = Corona::find_mechanics(handle);
        device->mass = 3.0f;
        device->restitution = 0.5f;
    }

    CHECK(!Corona::mechanics_row(handle).has_value());

    Corona::publish_mechanics_snapshot();
    CHECK(Corona::mechanics_row(handle).has_value());
    CHECK(Corona::mechanics_row(handle)->mass == 3.0f);
    CHECK(Corona::mechanics_row(handle)->restitution == 0.5f);

    // 命令：pending 立刻可见，已提交值不变
    Corona::MechanicsUpdateCommand command{};
    command.mechanics_handle = handle;
    command.fields = Corona::MechanicsField::Mass | Corona::MechanicsField::BodyType;
    command.mass = 7.5f;
    command.body_type = Corona::BodyType::Static;
    channel.write(command);

    CHECK(Corona::mechanics_view(handle)->mass == 7.5f);
    CHECK(Corona::mechanics_view(handle)->body_type == Corona::BodyType::Static);
    CHECK(Corona::mechanics_row(handle)->mass == 3.0f);
    CHECK(Corona::mechanics_row(handle)->body_type == Corona::BodyType::Dynamic);

    // LatestWins：同 handle 再推一条，合并成最后一条
    command.mass = 8.5f;
    channel.write(command);
    const auto drained = channel.begin_apply();
    CHECK(Corona::mechanics_view(handle)->mass == 8.5f);
    CHECK(drained.size() == 1);
    CHECK(drained[0].mass == 8.5f);
    CHECK(Corona::has_mechanics_field(drained[0].fields, Corona::MechanicsField::BodyType));

    // 模拟 Mechanics 应用后再发布：pending 视图与已提交值收敛
    for (const auto& incoming : drained) {
        if (auto device = Corona::find_mechanics(incoming.mechanics_handle)) {
            if (Corona::has_mechanics_field(incoming.fields, Corona::MechanicsField::Mass)) {
                device->mass = incoming.mass;
            }
            if (Corona::has_mechanics_field(incoming.fields, Corona::MechanicsField::BodyType)) {
                device->body_type = incoming.body_type;
            }
        }
    }
    Corona::publish_mechanics_snapshot();
    CHECK(Corona::mechanics_view(handle)->mass == 8.5f);
    CHECK(Corona::mechanics_row(handle)->mass == 8.5f);

    channel.clear_pending();
    Corona::Ecs::destroy(handle);
}

void test_optics_command_and_snapshot() {
    auto& hub = SharedDataHub::instance();
    auto& channel = Corona::OpticsCommandChannel::instance();
    channel.clear_pending();

    const auto handle = Corona::Ecs::create_optics_entity(Corona::Ecs::CreateOpticsPayload{});
    CHECK(handle != 0);
    {
        auto device = Corona::find_optics(handle);
        device->metallic = 0.25f;
        device->roughness = 0.75f;
    }

    CHECK(!Corona::optics_row(handle).has_value());
    Corona::OpticsUpdateCommand material{};
    material.optics_handle = handle;
    material.fields = Corona::OpticsField::MaterialOverrides;
    channel.write(material);
    CHECK(!Corona::optics_view(handle, false)->visible);
    CHECK(Corona::optics_view(handle, true)->visible);
    channel.clear_pending();
    Corona::publish_optics_snapshot();
    CHECK(Corona::optics_view(handle, false)->visible);
    CHECK(Corona::optics_row(handle).has_value());
    CHECK(Corona::optics_row(handle)->metallic == 0.25f);
    CHECK(Corona::optics_row(handle)->roughness == 0.75f);

    // 命令：pending 立刻可见，已提交值不变
    Corona::OpticsUpdateCommand command{};
    command.optics_handle = handle;
    command.fields = Corona::OpticsField::Metallic | Corona::OpticsField::Visible;
    command.metallic = 0.9f;
    command.visible = false;
    channel.write(command);

    CHECK(Corona::optics_view(handle)->metallic == 0.9f);
    CHECK(Corona::optics_view(handle)->visible == false);
    CHECK(Corona::optics_row(handle)->metallic == 0.25f);
    CHECK(Corona::optics_row(handle)->visible == true);

    // LatestWins：同 handle 再推一条，合并成最后一条
    command.metallic = 0.95f;
    channel.write(command);
    const auto drained = channel.begin_apply();
    CHECK(Corona::optics_view(handle)->metallic == 0.95f);
    CHECK(drained.size() == 1);
    CHECK(drained[0].metallic == 0.95f);
    CHECK(Corona::has_optics_field(drained[0].fields, Corona::OpticsField::Visible));

    for (const auto& incoming : drained) {
        auto* device = Corona::find_optics(incoming.optics_handle);
        auto* visibility = Corona::find_visibility(incoming.optics_handle);
        if (device && visibility) Corona::apply_optics_update(*device, *visibility, incoming);
    }
    Corona::publish_optics_snapshot();
    CHECK(Corona::optics_view(handle)->metallic == 0.95f);
    CHECK(Corona::optics_row(handle)->metallic == 0.95f);
    CHECK(Corona::optics_row(handle)->visible == false);

    channel.clear_pending();
    Corona::Ecs::destroy(handle);
}

void test_acoustics_command_and_snapshot() {
    auto& hub = SharedDataHub::instance();
    auto& channel = Corona::AcousticsCommandChannel::instance();
    channel.clear_pending();

    const auto handle = Corona::Ecs::create_acoustics_entity(Corona::Ecs::CreateAcousticsPayload{});
    CHECK(handle != 0);
    {
        auto device = Corona::Ecs::try_get<Corona::AcousticsDevice>(handle);
        device->volume = 0.4f;
        device->resource_id = 42;
    }

    Corona::publish_acoustics_snapshot();
    CHECK(Corona::acoustics_row(handle).has_value());
    CHECK(Corona::acoustics_row(handle)->volume == 0.4f);
    CHECK(Corona::acoustics_row(handle)->resource_id == 42);

    // 先绑资源再读：pending 必须可见（脚本常见用法：set_audio_resource 后立刻 play）
    Corona::AcousticsUpdateCommand command{};
    command.acoustics_handle = handle;
    command.fields = Corona::AcousticsField::ResourceId | Corona::AcousticsField::Volume;
    command.resource_id = 99;
    command.volume = 0.8f;
    channel.write(command);

    CHECK(Corona::acoustics_view(handle)->resource_id == 99);
    CHECK(Corona::acoustics_view(handle)->volume == 0.8f);
    CHECK(Corona::acoustics_row(handle)->resource_id == 42);  // 已提交值不变

    // 应用 + 发布后收敛
    const auto drained = channel.begin_apply();
    CHECK(Corona::acoustics_view(handle)->resource_id == 99);
    CHECK(drained.size() == 1);
    for (const auto& incoming : drained) {
        if (auto device = Corona::Ecs::try_get<Corona::AcousticsDevice>(incoming.acoustics_handle)) {
            if (Corona::has_acoustics_field(incoming.fields, Corona::AcousticsField::ResourceId)) {
                device->resource_id = incoming.resource_id;
            }
            if (Corona::has_acoustics_field(incoming.fields, Corona::AcousticsField::Volume)) {
                device->volume = incoming.volume;
            }
        }
    }
    Corona::publish_acoustics_snapshot();
    CHECK(Corona::acoustics_row(handle)->resource_id == 99);
    CHECK(Corona::acoustics_view(handle)->resource_id == 99);

    // 无快照、只有 pending 时也要能读出来
    const auto fresh = Corona::Ecs::create_acoustics_entity(Corona::Ecs::CreateAcousticsPayload{});
    Corona::AcousticsUpdateCommand bind{};
    bind.acoustics_handle = fresh;
    bind.fields = Corona::AcousticsField::ResourceId;
    bind.resource_id = 7;
    channel.write(bind);
    CHECK(Corona::acoustics_view(fresh)->resource_id == 7);
    channel.clear_pending();
    Corona::Ecs::destroy(fresh);

    channel.clear_pending();
    Corona::Ecs::destroy(handle);
}

void test_mechanics_structural_commands() {
    auto& hub = SharedDataHub::instance();
    auto& structural = Corona::MechanicsStructuralChannel::instance();
    structural.commands().clear();

    const auto handle = Corona::Ecs::create_mechanics_entity(Corona::Ecs::CreateMechanicsPayload{});
    int hits = 0;

    Corona::MechanicsCallbackBinding binding{};
    binding.mechanics_handle = handle;
    binding.kind = Corona::MechanicsCallbackBinding::Kind::OnMove;
    binding.on_move = [&hits]() { ++hits; };
    structural.commands().push(std::move(binding));

    // 应用之前槽位里没有回调
    if (auto device = Corona::find_mechanics(handle)) {
        CHECK(!device->on_move_callback);
    } else {
        CHECK(false);
    }

    CHECK(Corona::apply_pending_mechanics_structural_commands());
    CHECK(!Corona::apply_pending_mechanics_structural_commands());  // 幂等：没有命令

    if (auto device = Corona::find_mechanics(handle)) {
        CHECK(static_cast<bool>(device->on_move_callback));
        if (device->on_move_callback) {
            device->on_move_callback();
        }
    } else {
        CHECK(false);
    }
    CHECK(hits == 1);

    // Fifo：两条按序全量应用，后者覆盖前者（顺序不能被打乱）
    Corona::MechanicsCallbackBinding first{};
    first.mechanics_handle = handle;
    first.kind = Corona::MechanicsCallbackBinding::Kind::OnMove;
    first.on_move = [&hits]() { hits += 10; };
    structural.commands().push(std::move(first));
    Corona::MechanicsCallbackBinding second{};
    second.mechanics_handle = handle;
    second.kind = Corona::MechanicsCallbackBinding::Kind::OnMove;
    second.on_move = [&hits]() { hits += 100; };
    structural.commands().push(std::move(second));

    CHECK(Corona::apply_pending_mechanics_structural_commands());
    if (auto device = Corona::find_mechanics(handle)) {
        if (device->on_move_callback) {
            device->on_move_callback();
        }
    }
    CHECK(hits == 101);  // 1 + 100

    structural.commands().clear();
    Corona::Ecs::destroy(handle);
}

void test_camera_release_queue_is_fifo() {
    auto& hub = SharedDataHub::instance();
    (void)hub.drain_camera_releases();  // 清掉其它用例可能残留的释放命令

    const auto first = Corona::Ecs::create_camera_entity(Corona::Ecs::CreateCameraPayload{});
    const auto second = Corona::Ecs::create_camera_entity(Corona::Ecs::CreateCameraPayload{});
    CHECK(first != 0 && second != 0);

    hub.enqueue_camera_release({.camera_handle = first});
    hub.enqueue_camera_release({.camera_handle = second});

    const auto releases = hub.drain_camera_releases();
    CHECK(releases.size() == 2);        // Fifo：不合并
    CHECK(releases[0].camera_handle == first);
    CHECK(releases[1].camera_handle == second);
    CHECK(hub.drain_camera_releases().empty());  // 取空后不重复投递

    Corona::Ecs::destroy(first);
    Corona::Ecs::destroy(second);
}

void test_camera_viewport_queue_coalescing() {
    auto& hub = SharedDataHub::instance();
    (void)hub.drain_camera_state_updates();

    const auto camera = Corona::Ecs::create_camera_entity(Corona::Ecs::CreateCameraPayload{});
    for (int i = 0; i < 4; ++i) {
        Corona::CameraStateUpdateCommand command{};
        command.camera_handle = camera;
        command.fields = Corona::CameraStateUpdateField::Viewport;
        command.view_open = true;
        command.view_x = i;
        command.view_width = 100 + i;
        command.view_height = 100;
        command.render_width = 100;
        command.render_height = 100;
        hub.enqueue_camera_state_update(std::move(command));
    }

    const auto updates = hub.drain_camera_state_updates();
    CHECK(updates.size() == 1);              // LatestWins：同一相机的状态更新合并
    CHECK(updates[0].view_width == 103);     // 最后一次提交生效
    CHECK(updates[0].view_x == 3);
    CHECK(hub.drain_camera_state_updates().empty());

    // 默认 surface 不再是命令队列：无效输入丢弃，有效输入覆盖并推进版本号
    const auto before = hub.default_surface_version();
    hub.set_default_surface({}, 0, 0);
    CHECK(hub.default_surface_version() == before);
    hub.set_default_surface({1, 1}, 64, 32);
    CHECK(hub.default_surface_version() == before + 1);
    const auto taken = hub.default_surface();
    CHECK(taken.has_value() && taken->width == 64 && taken->height == 32);

    hub.set_default_surface({2, 2}, 10, 20);
    hub.set_default_surface({3, 3}, 30, 40);
    const auto latest = hub.default_surface();
    CHECK(latest.has_value() && latest->width == 30 && latest->height == 40);
    hub.clear_default_surface({3, 2});
    CHECK(hub.default_surface().has_value());
    hub.clear_default_surface({3, 3});
    CHECK(!hub.default_surface().has_value());

    Corona::Ecs::destroy(camera);
}


void test_camera_api_construction_does_not_self_deadlock() {
    // 回归用例：Camera 构造函数曾在**持有相机槽位写锁的作用域内**派生快照行，
    // 而派生函数内部又 try_acquire_read 同一个槽位 —— shared_timed_mutex 不可重入，
    // 于是创建相机的线程自死锁（编辑器"创建世界"卡死就是这么来的）。
    // 若该缺陷回归，本用例会挂住而不是失败。
    Corona::Ecs::CreateCameraPayload payload{};
    payload.camera.position = ktm::fvec3{0.0f, 0.0f, -5.0f};
    payload.camera.forward = ktm::fvec3{0.0f, 0.0f, 1.0f};
    payload.camera.world_up = ktm::fvec3{0.0f, 1.0f, 0.0f};
    payload.camera.fov = 45.0f;
    const auto camera_device = payload.camera;
    const auto camera_handle = Corona::Ecs::create_camera_entity(std::move(payload));
    CHECK(camera_handle != 0);
    Corona::SharedDataHub::instance().seed_camera_snapshot(camera_handle, camera_device);

    const auto initial = Corona::SharedDataHub::instance().camera_view(camera_handle);
    CHECK(initial.position.z == -5.0f);   // 默认构造位置
    CHECK(initial.fov == 45.0f);

    // 读路径走快照 + pending，构造后即可读到值（不必等 DAG tick）
    Corona::CameraMoveCommand move{};
    move.camera_handle = camera_handle;
    move.position = ktm::fvec3{1.0f, 2.0f, 3.0f};
    move.forward = ktm::fvec3{0.0f, 0.0f, 1.0f};
    move.world_up = ktm::fvec3{0.0f, 1.0f, 0.0f};
    move.fov = 60.0f;
    Corona::SharedDataHub::instance().enqueue_camera_move(move);
    const auto moved = Corona::SharedDataHub::instance().camera_view(camera_handle);
    CHECK(moved.position.x == 1.0f && moved.position.y == 2.0f && moved.position.z == 3.0f);
    CHECK(moved.fov == 60.0f);
}

void test_acoustics_owner_snapshot() {
    // With no scene or playback, the real owner tick can consume component
    // commands without opening an audio device. Do not publish on its behalf.
    auto& channel = Corona::AcousticsCommandChannel::instance();
    channel.clear_pending();
    const auto handle = Corona::Ecs::create_acoustics_entity(Corona::Ecs::CreateAcousticsPayload{});
    Corona::AcousticsUpdateCommand command{};
    command.acoustics_handle = handle;
    command.fields = Corona::AcousticsField::Volume;
    command.volume = 0.75f;
    channel.write(command);
    command.fields = Corona::AcousticsField::AudioEnabled;
    command.audio_enabled = false;
    channel.write(command);
    command.fields = Corona::AcousticsField::ResourceId;
    command.resource_id = 42;
    channel.write(command);
    command.fields = Corona::AcousticsField::Volume;
    command.volume = 0.25f;
    channel.write(command);
    const auto pending = Corona::acoustics_view(handle);
    CHECK(pending && pending->volume == 0.25f);
    CHECK(pending && !pending->audio_enabled);
    CHECK(pending && pending->resource_id == 42);
    Corona::Systems::AcousticsSystem owner;
    owner.update();
    CHECK(!channel.pending().peek(handle).has_value());
    const auto committed = Corona::acoustics_view(handle);
    CHECK(committed.has_value());
    CHECK(committed && committed->volume == 0.25f);
    CHECK(committed && !committed->audio_enabled);
    CHECK(committed && committed->resource_id == 42);
    owner.update();
    CHECK(Corona::acoustics_view(handle).has_value());
    Corona::Ecs::destroy(handle);
    owner.update();
    CHECK(!Corona::acoustics_view(handle).has_value());
    channel.publish(Corona::AcousticsSnapshot{});
}

void test_transform_writer_order() {
    using namespace Corona;
    auto& hub = SharedDataHub::instance();
    const auto handle = Ecs::create_transform_entity({});
    Ecs::StructuralCommandChannel::instance().notify_owner_expected();
    CHECK(Ecs::add_tick_boundary_task(&Network::apply_pending_sync_boundary));
    Network::RemoteStateWrite remote{};
    remote.storage = Network::StorageID::ST_MODEL_TRANSFORM;
    remote.entity_seq = Ecs::seq_of(handle);
    remote.transform.xform[0] = 7.0f;
    remote.transform.xform[4] = 0.5f;
    bool accepted = false;
    std::thread sender([&] { accepted = Network::submit_remote_state(remote); });
    sender.join();
    CHECK(accepted && Network::sync_boundary_stats().remote_writes_pending == 1);

    TransformUpdateCommand local{};
    local.transform_handle = handle;
    local.fields = TransformField::Position;
    local.position.x = 12.0f;
    hub.enqueue_transform_update(local);
    run_tick_boundary_work();
    auto* pose = find_transform(handle);
    CHECK(pose->position.x == 12.0f);
    CHECK(pose->euler_rotation.y == 0.5f);
    // Simulate the physics writer between boundary application and publication.
    pose->position.y = -1.0f;
    publish_tick_snapshots();
    const auto row = hub.transform_row(handle);
    CHECK(row && row->position.x == 12.0f && row->position.y == -1.0f);
    CHECK(row && row->euler_rotation.y == 0.5f);
    Ecs::destroy(handle);
    Ecs::on_dag_thread_stopping();
}

}  // namespace

int main() {
    std::printf("== Interaction boundary (command + snapshot) tests ==\n");
    test_acoustics_owner_snapshot();
    test_camera_seed_and_committed_read();
    test_camera_pending_overlay();
    test_camera_move_coalescing();
    test_large_camera_batch();
    test_transform_command_and_snapshot();
    test_large_transform_batch();
    test_environment_publication_handoff();
    test_mechanics_command_and_snapshot();
    test_optics_command_and_snapshot();
    test_acoustics_command_and_snapshot();
    test_mechanics_structural_commands();
    test_camera_release_queue_is_fifo();
    test_camera_viewport_queue_coalescing();
    test_camera_api_construction_does_not_self_deadlock();
    test_transform_writer_order();

    if (g_failures == 0) {
        std::printf("OK: %d checks passed\n", g_checks);
        return 0;
    }
    std::printf("FAILED: %d of %d checks failed\n", g_failures, g_checks);
    return 1;
}
