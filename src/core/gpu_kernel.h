#pragma once

#include "gpu.h"
#include "dsl/compiler/compute.h"

#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

namespace Corona::Gpu {
// Record compute work on either a HardwareExecutor or an engine queue stream.
// The caller owns submission and synchronization.
template<class Signature>
class KernelRecorder {
    // Variant keys only identify branches within one compiled program.
    struct Cache {
        std::mutex mutex;
        std::map<ocarina::string, ::ComputePipeline<>> pipelines;
    };
    ocarina::KernelProgram<Signature> code_;
    std::shared_ptr<Cache> cache_ = std::make_shared<Cache>();

public:
    explicit KernelRecorder(ocarina::KernelProgram<Signature> code) : code_(std::move(code)) {}

    // Extents are invocation counts. Ocarina computes group counts and tile offsets.
    template<class Sink, class Dim, class... Values>
    std::size_t record(Sink& sink, Dim size, const Values&... values) const {
        if (!nonempty(size)) return 0;
        const auto& variant = code_.variant();
        const auto args = code_.encode(size, values...);
        std::lock_guard lock(cache_->mutex);
        const auto& pipeline = cache_->pipelines.try_emplace(variant.key, variant.compute).first->second;
        for (const auto& part : args.parts)
            sink << pipeline.dispatch(part.groups, part.push, args.bindings, args.uniform,
                                      args.arguments, args.address_offset, args.pointers);
        return args.parts.size();
    }

private:
    static bool nonempty(unsigned n) { return n != 0; }
    static bool nonempty(ocarina::uint2 n) { return n.x && n.y; }
    static bool nonempty(ocarina::uint3 n) { return n.x && n.y && n.z; }
};
} // namespace Corona::Gpu
