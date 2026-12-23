// Scene systems are DAG-only. The removed CORONA_SYSTEMS_DAG=0 switch must not select a
// per-system-thread assembly, and tick() must wait for the shared tick boundary.

#include <CoronaEngine.h>

#include <ecs/structural_commands.h>
#include <core/engine.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace {

int g_failures = 0;

void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

}  // namespace

int main() {
    using namespace Corona::Sdk;

#if defined(_WIN32)
    _putenv_s("CORONA_SYSTEMS_DAG", "0");
#else
    setenv("CORONA_SYSTEMS_DAG", "0", 1);
#endif

    EngineDesc desc{};
    corona_engine_desc_default(&desc);
    desc.systems = kSystemsScene;

    Engine& engine = Engine::instance();
    CHECK(engine.initialize(desc) == Status::Ok);
    if (!static_cast<bool>(engine)) return 1;

    // The removed switch must have no effect: the scene systems are assembled on the DAG and
    // install its shared tick boundary.
    CHECK(Corona::Ecs::StructuralCommandChannel::instance().tick_boundary_installed());

    // tick() waits for a boundary to advance rather than silently pacing an unowned frame.
    const auto boundaries_before = Corona::tick_boundary_count();
    engine.tick(0.0);
    CHECK(Corona::tick_boundary_count() > boundaries_before);

    // Pacing remains the host's decision after the boundary has advanced.
    const auto paced_started = std::chrono::steady_clock::now();
    engine.tick(0.03);
    const auto paced_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - paced_started)
                              .count();
    CHECK(paced_ms >= 25);

    auto scene_result = engine.create_scene();
    CHECK(static_cast<bool>(scene_result));
    if (!scene_result) {
        engine.shutdown();
        return 1;
    }
    CHECK(engine.destroy_scene(std::move(scene_result).value()) == Status::Ok);

    engine.shutdown();
    CHECK(!static_cast<bool>(engine));

    if (g_failures == 0) std::printf("SdkEngineDagTests: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
