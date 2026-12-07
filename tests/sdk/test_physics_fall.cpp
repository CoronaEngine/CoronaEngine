// ============================================================================
// 物理端到端（P0）：重力 + 环境地板
//
// 运行期写一个立方体 OBJ，经 SDK 导入并创建动态刚体，开模拟后验证：
//   1. 刚体真的下落（MechanicsDevice 接线生效）
//   2. EnvironmentDesc.floor_y 在物理步里生效（不再是死参数）
//   3. 落地后停住，没有穿地
// ============================================================================
#include <corona/sdk/corona_sdk.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

int g_failures = 0;
void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}
#define CHECK(expr) check((expr), #expr, __LINE__)

/// 1x1x1 cube centred on the origin: local bottom is y = -0.5.
const char* kCubeObj = R"(v -0.5 -0.5 -0.5
v 0.5 -0.5 -0.5
v 0.5 0.5 -0.5
v -0.5 0.5 -0.5
v -0.5 -0.5 0.5
v 0.5 -0.5 0.5
v 0.5 0.5 0.5
v -0.5 0.5 0.5
f 1 2 3 4
f 5 8 7 6
f 1 5 6 2
f 2 6 7 3
f 3 7 8 4
f 5 1 4 8
)";

std::filesystem::path write_fixture() {
    const auto directory = std::filesystem::current_path() / "physics-fall-test-assets";
    std::filesystem::create_directories(directory);
    const auto path = directory / "cube.obj";
    std::ofstream(path) << kCubeObj;
    return path;
}

float actor_y(const Corona::Sdk::Actor& actor) { return actor.transform().position.y; }

}  // namespace

int main() {
    using namespace Corona::Sdk;

    const auto engine_status = Engine::instance().initialize();
    CHECK(engine_status == Status::Ok);
    if (engine_status != Status::Ok) return 1;
    Engine& engine = Engine::instance();

    const auto model_path = write_fixture();

    auto scene_result = engine.create_scene();
    CHECK(static_cast<bool>(scene_result));
    if (!scene_result) return 1;
    Scene scene = std::move(scene_result).value();

    EnvironmentDesc environment{};
    corona_environment_desc_default(&environment);
    environment.gravity = ktm::fvec3{0.0f, -9.8f, 0.0f};
    environment.floor_y = 0.0f;
    environment.floor_restitution = 0.0f;
    environment.fixed_dt = 1.0f / 60.0f;
    CHECK(scene.set_environment(environment) == Status::Ok);
    CHECK(scene.set_simulation_enabled(true) == Status::Ok);

    // Geometry only preloads actors around a camera; without one the actor stays Unloaded and
    // never becomes resident, which also keeps it out of physics.
    CameraDesc camera_desc{};
    corona_camera_desc_default(&camera_desc);
    camera_desc.pose.position = ktm::fvec3{0.0f, 2.0f, -6.0f};
    camera_desc.pose.forward = ktm::fvec3{0.0f, 0.0f, 1.0f};
    auto camera_result = scene.create_camera(camera_desc);
    CHECK(static_cast<bool>(camera_result));

    engine.tick(0.0);
    engine.tick(0.0);

    ActorDesc desc{};
    corona_actor_desc_default(&desc);
    desc.name = "falling-cube";
    desc.guid = "falling-cube";
    GeometryDesc geometry{};
    corona_geometry_desc_default(&geometry);
    geometry.model = model_path.string();
    desc.geometry = geometry;
    MechanicsDesc body{};
    corona_mechanics_desc_default(&body);
    body.body = BodyType::Dynamic;
    body.mass = 1.0f;
    body.restitution = 0.0f;
    desc.mechanics = body;
    desc.transform.position = ktm::fvec3{0.0f, 3.0f, 0.0f};

    auto actor_result = scene.create_actor(desc);
    CHECK(static_cast<bool>(actor_result));
    if (!actor_result) return 1;
    Actor actor = std::move(actor_result).value();

    // Wait for the async import/build to finish; residency follows the load-finished event.
    bool ready = false;
    for (int i = 0; i < 600 && !ready; ++i) {
        engine.tick(0.0);
        ready = actor.asset_state() == AssetState::Ready;
    }
    CHECK(ready);
    if (!ready) return 1;

    // Give Geometry/Mechanics a couple of frames to publish residency and AABB.
    for (int i = 0; i < 8; ++i) engine.tick(0.0);

    // The model AABB gives the expected resting height: floor_y + floor_eps + half height.
    // (Actor::bounds() is model space; the actor scale is 1.)
    const Aabb local_bounds = actor.bounds();
    const float half_height = (local_bounds.max.y - local_bounds.min.y) * 0.5f;
    CHECK(half_height > 0.0f);

    float lowest = actor_y(actor);
    bool fell = false;
    float previous = lowest;
    int still_frames = 0;
    for (int i = 0; i < 600; ++i) {
        engine.tick(0.0);
        const float y = actor_y(actor);
        lowest = std::min(lowest, y);
        if (y < 2.5f) fell = true;
        if (std::fabs(y - previous) < 1e-3f) {
            ++still_frames;
        } else {
            still_frames = 0;
        }
        previous = y;
        if (fell && still_frames >= 10) break;
    }

    const float final_y = actor_y(actor);
    const float expected_rest = 0.01f + half_height;  // floor_y + floor_eps + half height
    CHECK(fell);
    CHECK(std::isfinite(final_y));
    // Resting on the floor, not through it and not still in the air.
    CHECK(final_y > expected_rest - 0.15f);
    CHECK(final_y < expected_rest + 0.25f);

    if (g_failures == 0) {
        std::printf("SdkPhysicsFallTests: all checks passed (rest y = %.3f)\n", final_y);
    }
    Engine::instance().shutdown();
    return g_failures == 0 ? 0 : 1;
}
