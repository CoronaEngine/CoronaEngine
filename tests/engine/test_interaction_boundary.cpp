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

#include <corona/ecs/structural_commands.h>
#include <corona/shared_data_hub.h>
#include <corona/systems/mechanics/mechanics_commands.h>
#include <corona/systems/mechanics/mechanics_structural_commands.h>
#include <corona/systems/optics/optics_commands.h>
#include <corona/systems/acoustics/acoustics_commands.h>
#include <corona/systems/acoustics/acoustics_system.h>

#include <cstdio>
#include <cstdint>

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

    hub.seed_camera_snapshot(handle);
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
    hub.seed_camera_snapshot(handle);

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
    hub.publish_camera_snapshot();

    CHECK(hub.camera_view(handle).position.x == 10.0f);
    CHECK(hub.camera_row(handle)->position.x == 10.0f);
    CHECK(hub.camera_row(handle)->width == 1024);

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

    const auto drained = hub.drain_transform_updates();
    CHECK(drained.size() == 1);

    hub.enqueue_transform_update(update);
    hub.clear_transform_updates(handle);
    CHECK(hub.transform_view(handle)->position.x == 5.0f);
    CHECK(hub.drain_transform_updates().empty());

    Corona::Ecs::destroy(handle);
}

void test_mechanics_command_and_snapshot() {
    auto& hub = SharedDataHub::instance();
    auto& channel = Corona::MechanicsCommandChannel::instance();
    channel.commands().clear();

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
    channel.commands().push(command);

    CHECK(Corona::mechanics_view(handle)->mass == 7.5f);
    CHECK(Corona::mechanics_view(handle)->body_type == Corona::BodyType::Static);
    CHECK(Corona::mechanics_row(handle)->mass == 3.0f);
    CHECK(Corona::mechanics_row(handle)->body_type == Corona::BodyType::Dynamic);

    // LatestWins：同 handle 再推一条，合并成最后一条
    command.mass = 8.5f;
    channel.commands().push(command);
    const auto drained = channel.commands().drain();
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

    channel.commands().clear();
    Corona::Ecs::destroy(handle);
}

void test_optics_command_and_snapshot() {
    auto& hub = SharedDataHub::instance();
    auto& channel = Corona::OpticsCommandChannel::instance();
    channel.commands().clear();

    const auto handle = Corona::Ecs::create_optics_entity(Corona::Ecs::CreateOpticsPayload{});
    CHECK(handle != 0);
    {
        auto device = Corona::find_optics(handle);
        device->metallic = 0.25f;
        device->roughness = 0.75f;
    }

    CHECK(!Corona::optics_row(handle).has_value());
    Corona::publish_optics_snapshot();
    CHECK(Corona::optics_row(handle).has_value());
    CHECK(Corona::optics_row(handle)->metallic == 0.25f);
    CHECK(Corona::optics_row(handle)->roughness == 0.75f);

    // 命令：pending 立刻可见，已提交值不变
    Corona::OpticsUpdateCommand command{};
    command.optics_handle = handle;
    command.fields = Corona::OpticsField::Metallic | Corona::OpticsField::Visible;
    command.metallic = 0.9f;
    command.visible = false;
    channel.commands().push(command);

    CHECK(Corona::optics_view(handle)->metallic == 0.9f);
    CHECK(Corona::optics_view(handle)->visible == false);
    CHECK(Corona::optics_row(handle)->metallic == 0.25f);
    CHECK(Corona::optics_row(handle)->visible == true);

    // LatestWins：同 handle 再推一条，合并成最后一条
    command.metallic = 0.95f;
    channel.commands().push(command);
    const auto drained = channel.commands().drain();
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

    channel.commands().clear();
    Corona::Ecs::destroy(handle);
}

void test_acoustics_command_and_snapshot() {
    auto& hub = SharedDataHub::instance();
    auto& channel = Corona::AcousticsCommandChannel::instance();
    channel.commands().clear();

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
    channel.commands().push(command);

    CHECK(Corona::acoustics_view(handle)->resource_id == 99);
    CHECK(Corona::acoustics_view(handle)->volume == 0.8f);
    CHECK(Corona::acoustics_row(handle)->resource_id == 42);  // 已提交值不变

    // 应用 + 发布后收敛
    const auto drained = channel.commands().drain();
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
    channel.commands().push(bind);
    CHECK(Corona::acoustics_view(fresh)->resource_id == 7);
    channel.commands().clear();
    Corona::Ecs::destroy(fresh);

    channel.commands().clear();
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
    (void)hub.drain_camera_viewport_updates();

    const auto camera = Corona::Ecs::create_camera_entity(Corona::Ecs::CreateCameraPayload{});
    for (int i = 0; i < 4; ++i) {
        hub.enqueue_camera_viewport_update({
            .camera_handle = camera,
            .surface = nullptr,
            .view_open = true,
            .x = i,
            .y = 0,
            .width = 100 + i,
            .height = 100,
            .render_width = 100,
            .render_height = 100,
        });
    }

    const auto updates = hub.drain_camera_viewport_updates();
    CHECK(updates.size() == 1);              // LatestWins
    CHECK(updates[0].width == 103);          // 最后一次提交生效
    CHECK(updates[0].x == 3);
    CHECK(hub.drain_camera_viewport_updates().empty());

    // 默认 surface 仍保持"单槽"语义（与视口队列不共用锁）
    hub.enqueue_default_surface_camera_update({.surface = nullptr, .width = 0, .height = 0});
    CHECK(!hub.take_default_surface_camera_update().has_value());  // 无效输入被丢弃
    hub.enqueue_default_surface_camera_update(
        {.surface = reinterpret_cast<void*>(0x1), .width = 64, .height = 32});
    const auto taken = hub.take_default_surface_camera_update();
    CHECK(taken.has_value());
    CHECK(taken->width == 64);
    CHECK(!hub.take_default_surface_camera_update().has_value());

    // 单槽语义：连续两次提交只保留最后一次
    hub.enqueue_default_surface_camera_update(
        {.surface = reinterpret_cast<void*>(0x2), .width = 10, .height = 20});
    hub.enqueue_default_surface_camera_update(
        {.surface = reinterpret_cast<void*>(0x3), .width = 30, .height = 40});
    const auto latest = hub.take_default_surface_camera_update();
    CHECK(latest.has_value());
    CHECK(latest->width == 30);
    CHECK(latest->height == 40);

    Corona::Ecs::destroy(camera);
}

void test_viewport_ui_mode_and_calibration_are_per_camera() {
    auto& hub = SharedDataHub::instance();
    const auto camera = Corona::Ecs::create_camera_entity(Corona::Ecs::CreateCameraPayload{});
    const auto other = Corona::Ecs::create_camera_entity(Corona::Ecs::CreateCameraPayload{});
    CHECK(hub.viewport_ui_state(camera).mode == Corona::ViewportUiMode::Flat2D);

    hub.set_viewport_ui_mode(camera, Corona::ViewportUiMode::Stereo3D);
    Corona::ViewportUiCalibration calibration;
    calibration.lenticular_pitch = 6.f;
    hub.set_viewport_ui_calibration(camera, calibration);
    const auto state = hub.viewport_ui_state(camera);
    CHECK(state.camera_handle == camera);
    CHECK(state.mode == Corona::ViewportUiMode::Stereo3D);
    CHECK(state.calibration.lenticular_pitch == 6.f);

    // Session state is per camera: one viewport cannot configure another.
    const auto peer = hub.viewport_ui_state(other);
    CHECK(peer.mode == Corona::ViewportUiMode::Flat2D);
    CHECK(peer.calibration.lenticular_pitch != 6.f);

    Corona::Ecs::destroy(other);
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
    const auto camera_handle = Corona::Ecs::create_camera_entity(std::move(payload));
    CHECK(camera_handle != 0);
    Corona::SharedDataHub::instance().seed_camera_snapshot(camera_handle);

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
    channel.commands().clear();
    const auto handle = Corona::Ecs::create_acoustics_entity(Corona::Ecs::CreateAcousticsPayload{});
    Corona::AcousticsUpdateCommand command{};
    command.acoustics_handle = handle;
    command.fields = Corona::AcousticsField::Volume;
    command.volume = 0.75f;
    channel.commands().push(command);
    command.fields = Corona::AcousticsField::AudioEnabled;
    command.audio_enabled = false;
    channel.commands().push(command);
    command.fields = Corona::AcousticsField::ResourceId;
    command.resource_id = 42;
    channel.commands().push(command);
    command.fields = Corona::AcousticsField::Volume;
    command.volume = 0.25f;
    channel.commands().push(command);
    const auto pending = Corona::acoustics_view(handle);
    CHECK(pending && pending->volume == 0.25f);
    CHECK(pending && !pending->audio_enabled);
    CHECK(pending && pending->resource_id == 42);
    Corona::Systems::AcousticsSystem owner;
    owner.update();
    CHECK(!channel.commands().peek(handle).has_value());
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
    channel.snapshots().publish(Corona::AcousticsSnapshot{});
}

}  // namespace

int main() {
    std::printf("== Interaction boundary (command + snapshot) tests ==\n");
    test_acoustics_owner_snapshot();
    test_camera_seed_and_committed_read();
    test_camera_pending_overlay();
    test_camera_move_coalescing();
    test_transform_command_and_snapshot();
    test_mechanics_command_and_snapshot();
    test_optics_command_and_snapshot();
    test_acoustics_command_and_snapshot();
    test_mechanics_structural_commands();
    test_camera_release_queue_is_fifo();
    test_camera_viewport_queue_coalescing();
    test_viewport_ui_mode_and_calibration_are_per_camera();
    test_camera_api_construction_does_not_self_deadlock();

    if (g_failures == 0) {
        std::printf("OK: %d checks passed\n", g_checks);
        return 0;
    }
    std::printf("FAILED: %d of %d checks failed\n", g_failures, g_checks);
    return 1;
}