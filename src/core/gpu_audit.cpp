#include <core/gpu_audit.h>
#include <horizon/submission_observer.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <thread>
#include <utility>
#ifdef _WIN32
#include <windows.h>
#endif

namespace Corona::Gpu::Audit {
namespace {

using Counter = std::atomic_uint64_t;
struct Counters {
    Counter logical{}, submits{}, presents{}, off_submits{}, off_presents{};
    Counter waits{}, wait_ns{}, acquires{}, acquire_ns{}, uploads{}, ticks{};
};
constinit Counters totals;

struct Context {
    std::string_view system{"unattributed"}, phase{"external"};
    bool dag{};
};
thread_local Context current;

std::uint64_t thread_id() noexcept {
#ifdef _WIN32
    return ::GetCurrentThreadId();
#else
    return std::hash<std::thread::id>{}(std::this_thread::get_id());
#endif
}

using Event = horizon::SubmissionEvent;
void trace(const char* operation, std::uint64_t duration = 0, const Event* event = nullptr,
           std::uint64_t bytes = 0) noexcept {
    using namespace std::chrono;
    const auto now = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
    // Never initialize a logging backend or touch GPU resources inside a Vulkan
    // callback. One record per line makes editor, worker and DAG traces comparable.
    std::fprintf(stderr, "[GpuAudit] ts_ns=%lld tid=%llu dag=%d system=%.*s phase=%.*s op=%s "
                         "queue=%llu result=%d host_ns=%llu bytes=%llu\n",
        static_cast<long long>(now), static_cast<unsigned long long>(thread_id()), int(current.dag),
        int(current.system.size()), current.system.data(), int(current.phase.size()), current.phase.data(),
        operation, static_cast<unsigned long long>(event ? event->queue : 0), event ? event->result : 0,
        static_cast<unsigned long long>(duration), static_cast<unsigned long long>(bytes));
}

void native_event(const Event& event) noexcept {
    switch (event.kind) {
    case Event::Kind::Submit:
        totals.submits.fetch_add(1, std::memory_order_relaxed);
        if (!current.dag) totals.off_submits.fetch_add(1, std::memory_order_relaxed);
        trace("submit", event.elapsed_ns, &event);
        break;
    case Event::Kind::Present:
        totals.presents.fetch_add(1, std::memory_order_relaxed);
        if (!current.dag) totals.off_presents.fetch_add(1, std::memory_order_relaxed);
        trace("present", event.elapsed_ns, &event);
        break;
    case Event::Kind::Wait:
        totals.waits.fetch_add(1, std::memory_order_relaxed);
        totals.wait_ns.fetch_add(event.elapsed_ns, std::memory_order_relaxed);
        trace("wait", event.elapsed_ns, &event);
        break;
    case Event::Kind::Acquire:
        totals.acquires.fetch_add(1, std::memory_order_relaxed);
        totals.acquire_ns.fetch_add(event.elapsed_ns, std::memory_order_relaxed);
        trace("acquire", event.elapsed_ns, &event);
        break;
    }
}

// Install before the host initializes any systems, so startup submissions are
// counted too. Callback and Horizon live in the same shared runtime.
const bool enabled = [] {
    const char* value = std::getenv("CORONA_GPU_AUDIT");
    if (!value || std::string_view(value) != "1") return false;
    horizon::exchangeSubmissionObserver(native_event);
    return true;
}();

void observe_dag(Kernel::DagActivity activity, std::string_view node, std::uint64_t tick_ns) noexcept {
    switch (activity) {
    case Kernel::DagActivity::ThreadStart:
        current = {"DAG", "boundary", true};
        trace("start");
        break;
    case Kernel::DagActivity::Node:
        current = {node, "update", true};
        break;
    case Kernel::DagActivity::TickEnd:
        totals.ticks.fetch_add(1, std::memory_order_relaxed);
        current = {"DAG", "boundary", true};
        trace("tick", tick_ns);
        break;
    case Kernel::DagActivity::ThreadStop:
        trace("stop");
        current = {};
        break;
    }
}
} // namespace

Kernel::DagObserver dag_observer() noexcept {
    return enabled ? observe_dag : nullptr;
}

Scope::Scope(std::string_view system, std::string_view phase) noexcept {
    if (enabled) {
        system_ = std::exchange(current.system, system);
        phase_ = std::exchange(current.phase, phase);
    }
}

Scope::~Scope() {
    if (enabled) {
        current.system = system_;
        current.phase = phase_;
    }
}

void record_commit() noexcept {
    if (!enabled) return;
    totals.logical.fetch_add(1, std::memory_order_relaxed);
    trace("commit");
}

void record_upload(std::uint64_t bytes) noexcept {
    if (!enabled) return;
    totals.uploads.fetch_add(bytes, std::memory_order_relaxed);
    trace("ui_upload", 0, nullptr, bytes);
}

Snapshot snapshot() noexcept {
    return {totals.logical, totals.submits, totals.presents, totals.off_submits, totals.off_presents,
            totals.waits, totals.wait_ns, totals.acquires, totals.acquire_ns, totals.uploads, totals.ticks};
}

} // namespace Corona::Gpu::Audit
