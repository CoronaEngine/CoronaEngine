#include <core/gpu.h>
#include <horizon/submission_observer.h>
#include <kernel/system/systems_thread.h>
#include <kernel/system/system_base.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <semaphore>
#include <stdexcept>

namespace {
using namespace Corona;
using namespace std::chrono_literals;

void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

class TestSystem final : public Kernel::SystemBase {
public:
    std::string_view get_name() const override { return "AuditTest"; }
    int get_priority() const override { return 0; }
    bool initialize(Kernel::ISystemContext*) override { return true; }
    void shutdown() override {}
    void update() override {
        if (done_) return;
        done_ = true;
        try { execute(); }
        catch (...) { error = std::current_exception(); }
        completed.release();
    }
    std::binary_semaphore completed{0};
    std::function<void()> execute;
    std::exception_ptr error;
private:
    bool done_{};
};

void run_on_dag(std::function<void()> operation) {
    TestSystem system;
    system.execute = std::move(operation);
    Kernel::SystemsThreadConfig config;
    config.nodes.push_back({&system});
    config.observer = Gpu::Audit::dag_observer();
    Kernel::SystemsThread dag(std::move(config));
    check(dag.start(), "DAG start failed");
    check(system.completed.try_acquire_for(5s), "DAG did not emit GPU events");
    dag.stop();
    if (system.error) std::rethrow_exception(system.error);
}
} // namespace

int main(int argc, char**) try {
    const bool enabled = argc == 1;
    const auto native = horizon::exchangeSubmissionObserver(nullptr);
    check(bool(native) == enabled, "native observer registration mismatch");
    check(horizon::exchangeSubmissionObserver(native) == nullptr, "observer replacement failed");
    check(bool(Gpu::Audit::dag_observer()) == enabled, "scheduler observer registration mismatch");

    // Injecting native events at the DLL boundary keeps ordinary tests GPU-free.
    // The optional smoke path below also submits real work through Horizon.
    auto emit = [&] {
        Gpu::Audit::Scope scope{"AuditTest", "probe"};
        if (native) {
            using Kind = horizon::SubmissionEvent::Kind;
            native({Kind::Submit, 1, 0, 100});
            native({Kind::Present, 2, 0, 50});
            native({Kind::Wait, 1, 0, 25});
            native({Kind::Acquire, 0, 0, 40});
        }
        Gpu::Audit::record_upload(32);
        Gpu::Audit::record_commit();
    };
    emit();
    run_on_dag(emit);
    emit();
    const auto stats = Gpu::Audit::snapshot();
    const unsigned count = enabled ? 3 : 0;
    check(stats.logical_commits == count && stats.submits == count && stats.presents == count, "count mismatch");
    check(stats.off_dag_submits == (enabled ? 2 : 0) && stats.off_dag_presents == (enabled ? 2 : 0), "wrong owner");
    check(stats.waits == count && stats.wait_ns == count * 25 && stats.acquires == count &&
          stats.acquire_ns == count * 40, "timing mismatch");
    check(stats.ui_upload_bytes == count * 32 && (stats.ticks > 0) == enabled, "missing upload or tick");
    if (const char* smoke = std::getenv("CORONA_RUN_GPU_SMOKE"); smoke && std::string_view(smoke) == "1") {
        auto upload = [] {
            Gpu::Queue queue;
            const std::uint32_t pixel{};
            HardwareImage image(1, 1, HardwareImage::Format::BGRA8_SRGB, HardwareImage::Usage::SampledImage);
            Gpu::Queue::wait_completed(queue.stream() << image.copyFrom(&pixel) << Gpu::commit());
        };
        upload();
        const auto external = Gpu::Audit::snapshot();
        check((external.off_dag_submits > stats.off_dag_submits) == enabled, "missing external upload");
        run_on_dag(upload);
        const auto owned = Gpu::Audit::snapshot();
        check((owned.submits > external.submits) == enabled, "missing DAG upload");
        check(owned.off_dag_submits == external.off_dag_submits, "DAG misclassified as external");
        check(owned.logical_commits == stats.logical_commits + 2 * unsigned(enabled), "missing logical commit");
    }
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "GPU audit test failed: %s\n", error.what());
    return 1;
}
