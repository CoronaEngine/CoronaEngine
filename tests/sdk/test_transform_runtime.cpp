#include <CoronaEngine.h>
#include <kernel/execution/read_scope.h>
#include <core/engine.h>
#include <core/shared_data_hub.h>
#include <ecs/structural_commands.h>
#include <systems/optics/optics_commands.h>
#include <systems/geometry/scene_commands.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string_view>
#include <thread>

namespace {

int failures = 0;
void check(bool ok, const char* expression, int line) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expression);
}
#define CHECK(expr) check((expr), #expr, __LINE__)

// SharedDataHub::transform_view also sees pending commands. Check committed
// snapshots and independently sample the live component on the next boundary.
std::atomic<Corona::EntityId> handle{};
std::atomic<float> owner_x{};
std::atomic<bool> hold_owner{}, owner_held{};

bool wait_until(auto ready) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    do {
        if (ready()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < until);
    return false;
}

void observe_pose() {
    for (auto entity : Corona::Ecs::view<Corona::GeometryDevice>()) {
        const auto id = Corona::Ecs::to_handle(entity);
        const auto pose = Corona::find_geometry(id)->transform_handle;
        if (const auto* transform = Corona::find_transform(pose)) {
            handle = pose;
            owner_x = transform->position.x;
            if (hold_owner) {
                owner_held = true;
                (void)wait_until([] { return !hold_owner; });
                owner_held = false;
            }
        }
    }
}

bool committed(float x) {
    return wait_until([x] {
        const auto row = Corona::SharedDataHub::instance().transform_row(handle.load());
        return row && row->position.x == x && owner_x == x;
    });
}

int test_scene_runtime() {
    Corona::EngineRuntime runtime{Corona::EngineRuntime::SceneOnly{}};
    CHECK(!runtime.initialize({.systems = 0}));
    CHECK(!runtime.initialize({.systems = Corona::kEngineSystemNetwork}));
    CHECK(!runtime.initialize({.systems = Corona::kEngineSystemGeometry}));
    if (!runtime.initialize({.systems = Corona::kEngineSystemMechanics, .tick_rate = 50}) || !runtime.start()) {
        return 1;
    }
    CHECK(Corona::Ecs::StructuralCommandChannel::instance().slow_wait_diagnostic_threshold().count() == 40);
    CHECK(Corona::Ecs::add_tick_boundary_task(observe_pose));
    Corona::Ecs::CreateActorBundlePayload bundle{};
    bundle.transform.position.x = -3.0f;
    const auto created = Corona::Ecs::request_create_actor_bundle(std::move(bundle));
    CHECK(committed(-3.0f));
    CHECK(handle == created.transform);
    Corona::TransformUpdateCommand edit{};
    edit.transform_handle = created.transform;
    edit.fields = Corona::TransformField::Position;
    edit.position.x = 18.0f;
    Corona::SharedDataHub::instance().enqueue_transform_update(edit);
    CHECK(committed(18.0f));
    CHECK(!runtime.pump_ui());
    runtime.request_exit();
    CHECK(runtime.exit_requested());
    runtime.shutdown();
    CHECK(!runtime.is_running() && !runtime.is_initialized());
    return failures == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    using namespace Corona::Sdk;
    if (argc != 2) return 1;
    const std::string_view mode = argv[1];
    if (mode == "scene") return test_scene_runtime();
    EngineDesc desc{};
    corona_engine_desc_default(&desc);
    desc.systems = kSystemMechanics;
    if (mode == "geometry" || mode == "capped") desc.systems |= kSystemGeometry;
    if (mode == "acoustics") desc.systems |= kSystemAcoustics;
    if (mode == "capped") desc.systems |= kSystemOptics;
    auto& engine = Engine::instance();
    if (engine.initialize(desc) != Status::Ok) return 1;
    CHECK(Corona::Ecs::add_tick_boundary_task(observe_pose));
    auto scene_result = engine.create_scene();
    if (!scene_result) return 1;
    auto scene = std::move(scene_result).value();
    ActorDesc actor_desc{};
    corona_actor_desc_default(&actor_desc);
    actor_desc.transform.position.x = 1.0f;
    actor_desc.transform.scale.z = 4.0f;
    corona_mechanics_desc_default(&actor_desc.mechanics.emplace());
    // Stop after the create request settles but before the first tick can publish.
    hold_owner = true;
    auto result = scene.create_actor(actor_desc);
    if (!result) return 1;
    auto actor = std::move(result).value();
    auto& hub = Corona::SharedDataHub::instance();
    CHECK(wait_until([] { return owner_held.load(); }));
    CHECK(!hub.transform_row(handle.load()));
    CHECK(actor.transform().position.x == 1.0f);
    CHECK(actor.matrix()[3][0] == 1.0f && actor.matrix()[2][2] == 4.0f);
    hold_owner = false;
    CHECK(committed(1.0f));
    CHECK(!scene.simulation_enabled());
    hold_owner = true;
    CHECK(wait_until([] { return owner_held.load(); }));
    if (mode == "mechanics") {
        // SDK state is readable while the scene command is still queued.
        CHECK(scene.set_enabled(false) == Status::Ok);
        auto& queue = Corona::SceneCommandChannel::instance().commands();
        const auto submitted = queue.stats().pushed;
        CHECK(!scene.enabled() && queue.stats().applied < submitted);
        hold_owner = false;
        auto& progress = Corona::Ecs::StructuralCommandChannel::instance().progress_signal();
        CHECK(progress.wait_until(std::chrono::steady_clock::now() + std::chrono::seconds(3),
                                  [&] { return queue.stats().applied >= submitted; }));
        CHECK(scene.set_enabled(true) == Status::Ok);
        CHECK(scene.enabled());
        CHECK(wait_until([] { return !owner_held.load(); }));
        hold_owner = true;
        CHECK(wait_until([] { return owner_held.load(); }));
    }
    auto edit = actor.transform();
    edit.rotation.yaw = 0.75f;
    edit.scale.z = 2.0f;
    for (int i = 2; i <= 42; ++i) {
        edit.position.x = static_cast<float>(i);
        CHECK(actor.set_transform(edit) == Status::Ok);
        CHECK(actor.transform().position.x == edit.position.x);
        CHECK(actor.matrix()[3][0] == edit.position.x);
    }
    auto body = actor.mechanics();
    body.mass = 5.0f;
    CHECK(actor.set_mechanics(body) == Status::Ok);
    CHECK(actor.set_visible(false) == Status::Ok);
    {
        Corona::Kernel::State::ReadScope read;
        (void)actor.name();  // A metadata-only read starts the same cut.
        CHECK(actor.transform().position.x == 42.0f);
        CHECK(read.valid());
        auto newer = edit;
        newer.position.x = 43.0f;
        CHECK(actor.set_transform(newer) == Status::Ok);
        body.mass = 7.0f;
        CHECK(actor.set_mechanics(body) == Status::Ok);
        CHECK(actor.set_visible(true) == Status::Ok);
        CHECK(!actor.visible());
        CHECK(actor.mechanics().mass == 5.0f);
        CHECK(actor.matrix()[3][0] == 42.0f);
        CHECK(actor.transform().position.x == 42.0f);
        CHECK(!read.valid());
    }
    CHECK(actor.visible() && actor.mechanics().mass == 7.0f);
    CHECK(actor.transform().position.x == 43.0f);
    CHECK(actor.set_transform(edit) == Status::Ok);
    const auto target = hub.transform_progress().submitted();
    CHECK(hub.transform_progress().published() < target);
    CHECK(actor.transform().position.x == 42.0f);
    hold_owner = false;
    auto& progress = Corona::Ecs::StructuralCommandChannel::instance().progress_signal();
    CHECK(progress.wait_until(std::chrono::steady_clock::now() + std::chrono::seconds(3),
                              [&] { return hub.transform_progress().published() >= target; }));
    const auto row = hub.transform_row(handle.load());
    CHECK(row && row->position.x == 42.0f);
    CHECK(row && row->euler_rotation.y == 0.75f && row->scale.z == 2.0f);
    CHECK(committed(42.0f));

    auto matrix = ktm::fmat4x4::from_eye();
    matrix[0][1] = 0.375f;
    matrix[1][1] = -2.0f;
    matrix[3][0] = 73.0f;
    CHECK(actor.set_matrix(matrix) == Status::Ok);
    const auto actual = actor.matrix();
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) CHECK(actual[c][r] == matrix[c][r]);
    CHECK(actor.transform().scale.z == 1.0f);
    CHECK(actor.transform().rotation.yaw == 0.0f);
    CHECK(committed(73.0f));
    const auto affine = hub.transform_row(handle.load());
    CHECK(affine && affine->position.x == 73.0f && affine->affine_basis[0][1] == 0.375f);

    // No Optics consumer in this configuration. Inspect the real SDK request.
    if (mode == "mechanics") {
        CameraDesc camera_desc{};
        corona_camera_desc_default(&camera_desc);
        auto camera = scene.create_camera(camera_desc);
        CHECK(static_cast<bool>(camera));
        ScreenshotDesc shot{};
        shot.path = "transform-cutoff.png";
        CHECK(actor.set_transform(edit) == Status::Ok);
        const auto required = hub.transform_progress().submitted();
        const auto request = scene.request_screenshot(shot);
        CHECK(static_cast<bool>(request));
        auto requests = Corona::OpticsScreenshotCommandChannel::instance().commands().drain();
        CHECK(requests.size() == 1 && requests.front().required_transform_sequence == required);
        for (auto& item : requests) item.reply->complete(false);
        if (request) CHECK(scene.screenshot_state(request.value()).done);
    }
    CHECK(engine.destroy_scene(scene) == Status::Ok);
    CHECK(!actor && actor.set_transform(edit) == Status::StaleHandle);
    CHECK(wait_until([&] { return !hub.transform_view(handle.load()); }));
    engine.shutdown();
    return failures == 0 ? 0 : 1;
}
