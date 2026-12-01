// One engine per process: Engine::instance() hands out the only one, and several worlds at once
// are several scenes rather than several engines.

#include <corona/sdk/corona_sdk.h>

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

}  // namespace

int main() {
    using namespace Corona::Sdk;

    // Before initialize() the singleton exists but is inert.
    Engine& engine = Engine::instance();
    CHECK(!static_cast<bool>(engine));
    engine.tick(0.0);
    CHECK(engine.flush() == Status::ShuttingDown);
    CHECK(engine.capabilities() == 0);
    CHECK(engine.create_scene().status() == Status::ShuttingDown);

    EngineDesc desc{};
    corona_engine_desc_default(&desc);
    desc.systems = kSystemsScene;

    CHECK(Engine::instance().initialize(desc) == Status::Ok);
    CHECK(static_cast<bool>(engine));
    CHECK(engine.capabilities() != 0);

    // Initializing again is a no-op, not a second runtime.
    CHECK(Engine::instance().initialize(desc) == Status::Ok);

    engine.tick(0.0);
    engine.tick(0.0);
    CHECK(engine.flush() == Status::Ok);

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

    if (g_failures == 0) std::printf("SdkEngineTests: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}