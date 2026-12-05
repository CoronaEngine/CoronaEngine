// The legacy per-system-thread assembly (`CORONA_SYSTEMS_DAG=0`): there is no shared tick
// boundary, so `tick()` must not sit out the 200ms boundary budget waiting for a frame that no
// single thread produces. It still has to pace the host.

#include <corona/sdk/corona_sdk.h>

#include <corona/ecs/structural_commands.h>
#include <corona/engine.h>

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

    // Prove the fallback assembly is the one under test: no boundary hook was installed, and the
    // boundary counter therefore cannot advance.
    CHECK(!Corona::Ecs::StructuralCommandChannel::instance().tick_boundary_installed());

    auto scene_result = engine.create_scene();
    CHECK(static_cast<bool>(scene_result));
    if (!scene_result) return 1;

    // No boundary hook: a zero-dt tick returns immediately instead of waiting out the budget.
    const auto boundaries_before = Corona::tick_boundary_count();
    const auto idle_started = std::chrono::steady_clock::now();
    engine.tick(0.0);
    const auto idle_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - idle_started)
                             .count();
    CHECK(idle_ms < 150);
    CHECK(Corona::tick_boundary_count() == boundaries_before);

    // Pacing is still the host's: asking for one frame of wall time gives at least most of it.
    const auto paced_started = std::chrono::steady_clock::now();
    engine.tick(0.03);
    const auto paced_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - paced_started)
                              .count();
    CHECK(paced_ms >= 25);

    // The scene is usable on this path too.
    CHECK(engine.destroy_scene(std::move(scene_result).value()) == Status::Ok);

    engine.shutdown();
    CHECK(!static_cast<bool>(engine));

    if (g_failures == 0) std::printf("SdkEngineFallbackTests: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
