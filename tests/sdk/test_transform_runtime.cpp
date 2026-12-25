#include <CoronaEngine.h>
#include <core/engine.h>
#include <core/scene_runtime.h>
#include <core/shared_data_hub.h>
#include <ecs/structural_commands.h>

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

void observe_pose() {
    for (auto entity : Corona::Ecs::view<Corona::GeometryDevice>()) {
        const auto id = Corona::Ecs::to_handle(entity);
        const auto pose = Corona::find_geometry(id)->transform_handle;
        if (const auto* transform = Corona::find_transform(pose)) {
            handle = pose;
            owner_x = transform->position.x;
        }
    }
}

bool committed(float x) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    do {
        const auto row = Corona::SharedDataHub::instance().transform_row(handle.load());
        if (row && row->position.x == x && owner_x == x) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < until);
    return false;
}

int test_scene_runtime() {
    Corona::SceneRuntime runtime;
    if (!runtime.initialize({.systems = Corona::kEngineSystemMechanics}) || !runtime.start()) {
        return 1;
    }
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
    runtime.shutdown();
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
    corona_mechanics_desc_default(&actor_desc.mechanics.emplace());
    auto result = scene.create_actor(actor_desc);
    if (!result) return 1;
    auto actor = std::move(result).value();
    CHECK(committed(1.0f));
    CHECK(!scene.simulation_enabled());
    auto edit = actor.transform();
    edit.position.x = 42.0f;
    edit.rotation.yaw = 0.75f;
    edit.scale.z = 2.0f;
    CHECK(actor.set_transform(edit) == Status::Ok);
    CHECK(committed(42.0f));
    const auto row = Corona::SharedDataHub::instance().transform_row(handle.load());
    CHECK(row && row->euler_rotation.y == 0.75f && row->scale.z == 2.0f);

    auto matrix = ktm::fmat4x4::from_eye();
    matrix[0][1] = 0.375f;
    matrix[1][1] = -2.0f;
    matrix[3][0] = 73.0f;
    CHECK(actor.set_matrix(matrix) == Status::Ok);
    CHECK(committed(73.0f));
    const auto actual = actor.matrix();
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) CHECK(actual[c][r] == matrix[c][r]);
    CHECK(actor.transform().scale.z == 1.0f);
    CHECK(actor.transform().rotation.yaw == 0.0f);
    CHECK(engine.destroy_scene(scene) == Status::Ok);
    engine.shutdown();
    return failures == 0 ? 0 : 1;
}
