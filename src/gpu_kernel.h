#pragma once

#include <core/gpu.h>
#include "dsl/compiler/compute.h"

#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

namespace Corona::Gpu {
namespace detail {
// Variant keys only identify branches within one compiled program.
struct KernelPipelines {
    std::mutex mutex;
    std::map<ocarina::string, ::ComputePipeline<>> compute;
    std::map<ocarina::string, ::RayTracePipeline<>> trace;
};

// Shared by immediate executors, engine queue streams and Vision command batches.
// The caller controls submission, dependencies and completion.
template<class Emit>
std::size_t record_parts(Emit&& emit, KernelPipelines& cache, const ocarina::KernelVariant& variant,
                         ocarina::ShaderExecutionMode mode, const ocarina::DispatchArguments& args) {
    if (args.parts.empty()) return 0;
    std::lock_guard lock(cache.mutex);
    auto append = [&](const auto& pipeline) {
        for (const auto& part : args.parts)
            emit(pipeline.dispatch(part.groups, part.push, args.bindings, args.uniform,
                                      args.arguments, args.address_offset, args.pointers));
    };
    if (mode == ocarina::ShaderExecutionMode::RayTracingPipeline)
        append(cache.trace.try_emplace(variant.key, variant.rays).first->second);
    else
        append(cache.compute.try_emplace(variant.key, variant.compute).first->second);
    return args.parts.size();
}
} // namespace detail

template<class Signature>
class KernelRecorder {
    ocarina::KernelProgram<Signature> code_;
    std::shared_ptr<detail::KernelPipelines> cache_ = std::make_shared<detail::KernelPipelines>();

public:
    explicit KernelRecorder(ocarina::KernelProgram<Signature> code) : code_(std::move(code)) {}

    template<class T>
    void set(const ocarina::Var<T>& uniform, const T& value) { code_.set(uniform, value); }

    // Extents are invocation counts. Ocarina computes group counts and tile offsets.
    template<class Sink, class Dim, class... Values>
    std::size_t record(Sink& sink, Dim size, const Values&... values) const {
        if (!nonempty(size)) return 0;
        const auto& variant = code_.variant();
        const auto args = code_.encode(size, values...);
        return detail::record_parts([&](auto command) { sink << std::move(command); },
                                    *cache_, variant, code_.execution_mode(), args);
    }

private:
    static bool nonempty(unsigned n) { return n != 0; }
    static bool nonempty(ocarina::uint2 n) { return n.x && n.y; }
    static bool nonempty(ocarina::uint3 n) { return n.x && n.y && n.z; }
};
} // namespace Corona::Gpu
