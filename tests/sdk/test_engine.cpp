// One engine per process: Engine::instance() hands out the only one, and several worlds at once
// are several scenes rather than several engines.

#include <CoronaEngine.h>

#include "host_ui.h"

#include <chrono>
#include <cstdio>
#include <type_traits>
#include <utility>

namespace {

template <typename T, typename = void>
struct has_pump_ui : std::false_type {};

template <typename T>
struct has_pump_ui<T, std::void_t<decltype(std::declval<T&>().pump_ui())>> : std::true_type {};

// UI pumping is a host/editor capability, not part of the engine SDK contract.
static_assert(!has_pump_ui<Corona::Sdk::Engine>::value,
              "UI pumping must live in the host layer, not on Corona::Sdk::Engine");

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

    // Before initialize() the singleton exists but is inert.
    Engine& engine = Engine::instance();
    CHECK(!static_cast<bool>(engine));
    engine.tick(0.0);
    CHECK(engine.flush() == Status::ShuttingDown);
    CHECK(engine.create_scene().status() == Status::ShuttingDown);
    // An inert engine reports "done" so a host loop cannot spin on a no-op tick().
    CHECK(engine.should_exit());

    EngineDesc desc{};
    corona_engine_desc_default(&desc);
    desc.systems = kSystemsScene;

    CHECK(Engine::instance().initialize(desc) == Status::Ok);
    CHECK(static_cast<bool>(engine));

    // Initializing again is a no-op, not a second runtime.
    CHECK(Engine::instance().initialize(desc) == Status::Ok);

    // A scene-only assembly has no UI, so host pumping is a no-op rather than an error.
    CHECK(!Corona::Sdk::pump_host_ui(engine));

    // The host loop's exit sources: nothing has asked to stop yet, and request_exit() is the
    // one the signal handler uses.
    CHECK(!engine.should_exit());
    engine.request_exit();
    CHECK(engine.should_exit());

    engine.tick(0.0);
    engine.tick(0.0);
    CHECK(engine.flush() == Status::Ok);

    // tick() paces the host: it must take at least the requested time.
    const auto tick_started = std::chrono::steady_clock::now();
    engine.tick(0.05);
    const auto tick_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - tick_started)
                             .count();
    CHECK(tick_ms >= 50);

    // A scene can be created and destroyed while the engine runs.
    auto scene = engine.create_scene();
    CHECK(static_cast<bool>(scene));
    if (scene) {
        Scene live = std::move(scene).value();
        CHECK(static_cast<bool>(live));
        CHECK(engine.destroy_scene(live) == Status::Ok);
    }

    // Shutdown leaves a valid but inert instance. Re-initializing in the same process is
    // not supported yet: the GPU stack (Vision/Horizon) does not survive a second device
    // creation after the first engine was torn down.
    engine.shutdown();
    CHECK(!static_cast<bool>(engine));
    CHECK(engine.flush() == Status::ShuttingDown);
    CHECK(!Corona::Sdk::pump_host_ui(engine));

    if (g_failures == 0) std::printf("SdkEngineTests: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}