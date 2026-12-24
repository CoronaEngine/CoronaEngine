#pragma once

#include <kernel/system/dag_observer.h>

#include <cstdint>
#include <string_view>

// These functions are defined only in corona-gpu-runtime, alongside Horizon.
// The host, scene systems and separately loaded Vision DLLs share one audit.
namespace Corona::Gpu::Audit {

struct Snapshot {
    std::uint64_t logical_commits{};
    std::uint64_t submits{}, presents{};
    std::uint64_t off_dag_submits{}, off_dag_presents{};
    std::uint64_t waits{}, wait_ns{}, acquires{}, acquire_ns{};
    std::uint64_t ui_upload_bytes{}, ticks{};
};

// CORONA_GPU_AUDIT=1 at process startup enables observation only. Counters
// are process totals and individual fields can advance during a snapshot.
[[nodiscard]] Snapshot snapshot() noexcept;
[[nodiscard]] Kernel::DagObserver dag_observer() noexcept;
void record_commit() noexcept;
void record_upload(std::uint64_t bytes) noexcept;

// Explicit scope names are borrowed for the scope's lifetime. Restores the
// enclosing system and phase even on failed or nested submissions.
class Scope {
public:
    Scope(std::string_view system, std::string_view phase) noexcept;
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    std::string_view system_, phase_;
};

} // namespace Corona::Gpu::Audit
