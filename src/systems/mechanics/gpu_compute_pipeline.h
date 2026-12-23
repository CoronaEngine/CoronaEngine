#pragma once

#include "gpu_kernel.h"
#include "gpu_performance.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <shared_mutex>

namespace Corona::Systems {

// Horizon's AST builder pushes onto a process-wide function stack. The two
// Mechanics preparation workers must not interleave builds, even for different
// kernel signatures. Type lookup during argument encoding also consults the
// stack. Multiple readers can record together outside the build phase.
inline std::shared_mutex mechanics_ast_mutex;

#ifdef CORONA_MECHANICS_EMBED_SPIRV
// The offline compiler and the engine link the same kernel objects. Only
// the engine queries the live device and installs embedded modules.
ocarina::TargetCapabilities mechanics_compile_target();
#else
inline ocarina::TargetCapabilities mechanics_compile_target() {
    return ::ComputePipeline<>::capabilities();
}
#endif

// One compiled program and variant cache per specialization. All arguments
// belong to the dispatch snapshot, including the underlying buffer owners.
// The kernels use host-validated spans, guarded indices and the automatic
// logical-grid guard. Pass false to buffer read/write to avoid generating
// Ocarina's per-access Windows symbol trace on preparation threads.
template<class... Args>
class MechanicsKernel {
    std::optional<Gpu::KernelRecorder<void(Args...)>> recorder_;

public:
    void compile(const char* name, const std::function<void(ocarina::Var<Args>...)>& shader) {
        GpuPerformance::Scope timing{"pipeline.compile"};
        std::unique_lock lock(mechanics_ast_mutex);
        ocarina::Kernel<void(Args...)> kernel{shader};
        kernel.function()->set_block_dim(64u);
        recorder_.emplace(ocarina::compile_kernel(kernel, mechanics_compile_target(), name));
    }

    // The caller owns the stream's commit and wait boundaries. Ocarina guards
    // the last workgroup and tiles oversized grids with a global thread offset.
    template<class Sink, class... Values>
    void record(Sink& stream, std::uint32_t count, const Values&... args) const {
        if (!count) return;
        std::shared_lock lock(mechanics_ast_mutex);
        GpuPerformance::record_dispatch(recorder_.value().record(stream, count, args...));
    }
};

}  // namespace Corona::Systems
