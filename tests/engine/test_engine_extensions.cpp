#include <core/engine.h>
#include <core/engine_extensions.h>
#include <kernel/system/i_system.h>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string_view>

namespace {

int g_failures = 0;

void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

class FakeSystem final : public Corona::Kernel::ISystem {
   public:
    std::string_view name = "Fake";
    std::string_view get_name() const override { return name; }
    int get_priority() const override { return 0; }

    bool initialize(Corona::Kernel::ISystemContext*) override {
        initialized = true;
        return true;
    }
    void shutdown() override { initialized = false; }
    void update() override { ++updates; }

    int get_target_fps() const override { return 0; }
    Corona::Kernel::SystemState get_state() const override { return state; }

    void start() override { state = Corona::Kernel::SystemState::running; }
    void pause() override { state = Corona::Kernel::SystemState::paused; }
    void resume() override { state = Corona::Kernel::SystemState::running; }
    void stop() override { state = Corona::Kernel::SystemState::stopped; }

    float get_actual_fps() const override { return 0.0f; }
    float get_average_frame_time() const override { return 0.0f; }
    float get_max_frame_time() const override { return 0.0f; }
    std::uint64_t get_total_frames() const override { return 0; }
    void reset_stats() override {}

    bool initialized = false;
    int updates = 0;
    Corona::Kernel::SystemState state = Corona::Kernel::SystemState::idle;
};

}  // namespace

int main(int argc, char** argv) {
    using namespace Corona;

    clear_engine_system_providers();

    if (argc == 2 && std::string_view(argv[1]) == "--display-only") {
        CHECK(engine_systems_valid(kEngineSystemsScene));
        CHECK(engine_systems_valid(kEngineSystemMechanics | kEngineSystemAcoustics));
        CHECK(!engine_systems_valid(kEngineSystemAcoustics));
        CHECK(!engine_systems_valid(kEngineSystemMechanics | kEngineSystemOptics));
        CHECK(engine_systems_valid(kEngineSystemDisplay));
        CHECK(engine_systems_valid(kEngineSystemDisplay | kEngineSystemPresentation));
        CHECK(engine_systems_valid(kEngineSystemDisplay | kEngineSystemUi));
        CHECK(!engine_systems_valid(kEngineSystemDisplay | kEngineSystemOptics));
        CHECK(!engine_systems_valid(kEngineSystemDisplay | kEngineSystemGeometry));
        EngineRuntime runtime;
        CHECK(runtime.initialize({.systems = kEngineSystemDisplay}));
        CHECK(runtime.start());
        CHECK(!runtime.pump_ui());
        runtime.step();
        CHECK(!runtime.exit_requested());
        runtime.shutdown();
        return g_failures == 0 ? 0 : 1;
    }

    auto fake = std::make_shared<FakeSystem>();
    const auto factory = [fake]() -> std::shared_ptr<Kernel::ISystem> { return fake; };

    CHECK(!register_engine_system_provider(
        EngineSystemProvider{.bit = kEngineSystemGeometry, .name = "Bad", .create = factory}));
    CHECK(register_engine_system_provider(
        EngineSystemProvider{.bit = kEngineSystemScript, .name = "FakeScript", .create = factory}));
    CHECK(!register_engine_system_provider(
        EngineSystemProvider{.bit = kEngineSystemScript, .name = "Again", .create = factory}));
    CHECK(has_engine_system_provider(kEngineSystemScript));

    PresentationPump pump;
    CHECK(create_engine_system(kEngineSystemScript, &pump) == fake);

    clear_engine_system_providers();
    CHECK(!has_engine_system_provider(kEngineSystemScript));

    bool running = true;
    int stopped = 0;
    PresentationPump ui_pump;
    ui_pump.update = [fake] { fake->update(); };
    ui_pump.is_running = [&running] { return running; };
    ui_pump.stop = [&stopped] { ++stopped; };
    CHECK(register_engine_system_provider(EngineSystemProvider{
        .bit = kEngineSystemUi, .name = "FakeUi", .create = factory, .pump = ui_pump}));

    EngineRuntime runtime;
    auto extension = std::make_shared<FakeSystem>();
    extension->name = "demo.frame";
    CHECK(register_engine_system_provider(EngineSystemProvider{
        .bit = kEngineSystemExtension, .name = "demo.frame", .create = [extension] { return extension; }}));
    EngineOptions options{.systems = kEngineSystemUi | kEngineSystemExtension, .tick_rate = 120};
    CHECK(runtime.initialize(options));
    CHECK(!register_engine_system_provider(EngineSystemProvider{
        .bit = kEngineSystemScript, .name = "Late", .create = factory}));
    CHECK(runtime.start());
    CHECK(runtime.pump_ui());
    CHECK(fake->updates == 1);
    CHECK(fake->initialized);
    CHECK(extension->initialized && extension->state == Kernel::SystemState::running);

    running = false;
    CHECK(runtime.pump_ui());
    CHECK(runtime.exit_requested());

    runtime.shutdown();
    CHECK(!runtime.is_running() && !runtime.is_initialized());
    CHECK(stopped == 1);
    CHECK(!extension->initialized);

    clear_engine_system_providers();
    CHECK(register_engine_system_provider(
        EngineSystemProvider{.bit = kEngineSystemScript, .name = "Removable", .create = factory}));
    CHECK(unregister_engine_system_provider(kEngineSystemScript));
    CHECK(!has_engine_system_provider(kEngineSystemScript));
    CHECK(!unregister_engine_system_provider(kEngineSystemScript));
    if (g_failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    return 0;
}
