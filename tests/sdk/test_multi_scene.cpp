// Scenes are the unit of independence inside one engine: actors, cameras and the environment of
// one scene must not leak into another, and destroying one scene must leave the others intact.
//
// This is the assumption that makes a process-wide runtime context correct: one engine owns one
// set of systems, and scenes divide the data rather than duplicating the engine.

#include <CoronaEngine.h>

#include <cmath>
#include <cstdio>

namespace {

int g_failures = 0;

void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

bool near(float lhs, float rhs) { return std::fabs(lhs - rhs) < 1e-4f; }

}  // namespace

int main() {
    using namespace Corona::Sdk;

    EngineDesc engine_desc{};
    corona_engine_desc_default(&engine_desc);
    engine_desc.systems = kSystemsScene;

    const Status engine_status = Engine::instance().initialize(engine_desc);
    CHECK(engine_status == Status::Ok);
    if (engine_status != Status::Ok) return 1;
    Engine& engine = Engine::instance();

    SceneDesc desc_a{};
    corona_scene_desc_default(&desc_a);
    desc_a.name = "A";
    SceneDesc desc_b{};
    corona_scene_desc_default(&desc_b);
    desc_b.name = "B";

    auto scene_a_result = engine.create_scene(desc_a);
    auto scene_b_result = engine.create_scene(desc_b);
    if (!scene_a_result || !scene_b_result) return 1;
    Scene a = std::move(scene_a_result).value();
    Scene b = std::move(scene_b_result).value();

    CHECK(a.name() == "A");
    CHECK(b.name() == "B");

    // The same kinds of object in two scenes, with different values.
    ActorDesc actor_a_desc{};
    corona_actor_desc_default(&actor_a_desc);
    actor_a_desc.name = "actor-a";
    actor_a_desc.transform.position = ktm::fvec3{1.0f, 0.0f, 0.0f};

    ActorDesc actor_b_desc{};
    corona_actor_desc_default(&actor_b_desc);
    actor_b_desc.name = "actor-b";
    actor_b_desc.transform.position = ktm::fvec3{10.0f, 0.0f, 0.0f};

    auto actor_a_result = a.create_actor(actor_a_desc);
    auto actor_b_result = b.create_actor(actor_b_desc);
    if (!actor_a_result || !actor_b_result) return 1;
    Actor actor_a = std::move(actor_a_result).value();
    Actor actor_b = std::move(actor_b_result).value();
    // Actor ids are local to their scene and can be identical.
    CHECK(a.destroy_actor(actor_b) == Status::NotFound);
    CHECK(actor_a && actor_b);

    CameraDesc camera_a_desc{};
    corona_camera_desc_default(&camera_a_desc);
    camera_a_desc.pose.fov = 60.0f;
    CameraDesc camera_b_desc{};
    corona_camera_desc_default(&camera_b_desc);
    camera_b_desc.pose.fov = 30.0f;

    auto camera_a_result = a.create_camera(camera_a_desc);
    auto camera_b_result = b.create_camera(camera_b_desc);
    if (!camera_a_result || !camera_b_result) return 1;

    EnvironmentDesc env_a{};
    corona_environment_desc_default(&env_a);
    env_a.sun_intensity = 1.0f;
    EnvironmentDesc env_b{};
    corona_environment_desc_default(&env_b);
    env_b.sun_intensity = 2.0f;
    CHECK(a.set_environment(env_a) == Status::Ok);
    CHECK(b.set_environment(env_b) == Status::Ok);

    for (int frame = 0; frame < 3; ++frame) engine.tick(1.0 / 60.0);
    CHECK(engine.flush() == Status::Ok);

    // Counts are per scene.
    CHECK(a.actor_count() == 1);
    CHECK(b.actor_count() == 1);
    CHECK(a.camera_count() == 1);

    // Each scene keeps its own active camera: the first one added is selected.
    CHECK(static_cast<bool>(a.active_camera()));
    CHECK(static_cast<bool>(b.active_camera()));
    CHECK(near(a.active_camera().pose().fov, 60.0f));
    CHECK(near(b.active_camera().pose().fov, 30.0f));
    CHECK(b.camera_count() == 1);

    // Values are per scene.
    CHECK(near(actor_a.transform().position.x, 1.0f));
    CHECK(near(actor_b.transform().position.x, 10.0f));
    CHECK(actor_a.name() == "actor-a");
    CHECK(actor_b.name() == "actor-b");

    // Environments are per scene.
    CHECK(near(a.environment().sun_intensity, 1.0f));
    CHECK(near(b.environment().sun_intensity, 2.0f));

    // Switching the active camera is per scene and lands on the next tick.
    CameraDesc camera_a2_desc{};
    corona_camera_desc_default(&camera_a2_desc);
    camera_a2_desc.pose.fov = 20.0f;
    auto camera_a2_result = a.create_camera(camera_a2_desc);
    if (!camera_a2_result) return 1;
    Camera camera_a2 = std::move(camera_a2_result).value();
    CHECK(a.set_active_camera(camera_a2) == Status::Ok);
    engine.tick(1.0 / 60.0);
    CHECK(engine.flush() == Status::Ok);
    CHECK(near(a.active_camera().pose().fov, 20.0f));
    CHECK(near(b.active_camera().pose().fov, 30.0f));

    // Looking up an actor through one scene must not find the other's.
    CHECK(!a.actor_by_guid(actor_b.guid()));
    CHECK(!b.actor_by_guid(actor_a.guid()));

    // Destroying A leaves B untouched.
    CHECK(engine.destroy_scene(a) == Status::Ok);
    engine.tick(1.0 / 60.0);
    CHECK(engine.flush() == Status::Ok);
    CHECK(!static_cast<bool>(a));
    CHECK(!actor_a);
    CHECK(static_cast<bool>(b));
    CHECK(b.actor_count() == 1);
    CHECK(near(actor_b.transform().position.x, 10.0f));
    CHECK(near(b.environment().sun_intensity, 2.0f));

    // Initializing an already-initialized engine is a no-op, not a second runtime.
    CHECK(Engine::instance().initialize(engine_desc) == Status::Ok);
    CHECK(engine.destroy_scene(b) == Status::Ok);
    if (g_failures == 0) std::printf("SdkMultiSceneTests: all checks passed\n");
    Engine::instance().shutdown();
    return g_failures == 0 ? 0 : 1;
}
