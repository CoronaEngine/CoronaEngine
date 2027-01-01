#include <concurrency/thread_pool.h>
#include <core/engine.h>
#include <core/engine_extensions.h>
#include <dsl/compiler/compute.h>
#include <kernel/system/i_system.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <semaphore>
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

void check_kernel_executor() {
    using namespace Corona::Concurrency;
    auto& pool = ThreadPool::instance();
    constexpr auto compute = static_cast<std::size_t>(TaskClass::Compute);
    auto submitted = [&] { return pool.stats().submitted[compute]; };
    ocarina::TargetCapabilities caps{};
    caps.maxGroupSize = ktm::uvec3(256u, 256u, 64u);
    caps.maxGroupInvocations = 256u;
    ocarina::Kernel a = [](ocarina::BufferVar<uint32_t> out) { out.write(ocarina::dispatch_idx().x, 41u); };
    ocarina::Kernel b = [](ocarina::BufferVar<uint32_t> out) { out.write(ocarina::dispatch_idx().x, 42u); };
    if (std::thread::hardware_concurrency() > 1) {
        std::binary_semaphore ready[]{std::binary_semaphore{0}, std::binary_semaphore{0}};
        bool ok[2]{};
        auto build = [&](unsigned i, const auto& kernel) {
            ready[i].release();
            if (!ready[1 - i].try_acquire_for(std::chrono::seconds(10))) return;
            auto code = ocarina::compile_kernel(kernel, caps, "ce-pool");
            ok[i] = pool.executing_here() && !code.variant().compute.spirv.empty();
        };
        std::array<std::function<void()>, 2> jobs{[&] { build(0, a); }, [&] { build(1, b); }};
        auto before = submitted();
        ocarina::compile_independent_kernels(jobs, 2);
        CHECK(ok[0] && ok[1]);
        CHECK(submitted() > before);
    }
    const auto before = submitted();
    auto result = ocarina::async_compile_kernel(ocarina::move(a), caps, "ce-async");
    CHECK(!result.get().variant().compute.spirv.empty());
    CHECK(submitted() == before + 1);
    // With only one worker, queueing a child here and waiting on it would deadlock.
    auto nested = pool.submit(TaskClass::Compute, [&] {
        auto child = ocarina::async_compile_kernel(ocarina::move(b), caps, "ce-nested");
        return !child.get().variant().compute.spirv.empty();
    });
    CHECK(nested.get());
    CHECK(submitted() == before + 2);
}

class FakeSystem final : public Corona::Kernel::ISystem {
   public:
    std::string_view get_name() const override { return "Fake"; }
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
        CHECK(engine_systems_valid(kEngineSystemDisplay));
        CHECK(engine_systems_valid(kEngineSystemDisplay | kEngineSystemHtml));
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
    EngineOptions options{.systems = kEngineSystemUi, .tick_rate = 120};
    CHECK(runtime.initialize(options));
    if (argc == 2 && std::string_view(argv[1]) == "--kernel-compile") {
        check_kernel_executor();
        runtime.shutdown();
        return g_failures == 0 ? 0 : 1;
    }
    CHECK(!register_engine_system_provider(EngineSystemProvider{
        .bit = kEngineSystemScript, .name = "Late", .create = factory}));
    CHECK(runtime.start());
    CHECK(runtime.pump_ui());
    CHECK(fake->updates == 1);
    CHECK(fake->initialized);

    running = false;
    CHECK(runtime.pump_ui());
    CHECK(runtime.exit_requested());

    runtime.shutdown();
    CHECK(stopped == 1);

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
