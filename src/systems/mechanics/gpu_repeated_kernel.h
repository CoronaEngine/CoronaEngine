#pragma once

#include "gpu_compute_pipeline.h"

#include <bit>
#include <tuple>
#include <type_traits>
#include <vector>

namespace Corona::Systems {

// Bitonic passes and solver iterations repeatedly encode the same command,
// even though uploads change the contents of its buffers. Keep just the last
// sequence per kernel. Only the scalar words and buffer identities must match.
template<class... Args>
class RepeatedMechanicsKernel {
    template<class T>
    using KeyPart = std::conditional_t<std::is_arithmetic_v<T>, std::uint32_t, HardwareBuffer>;
    using Key = std::tuple<std::uint32_t, KeyPart<Args>...>;

    static const HardwareBuffer& key_part(const HardwareBuffer& buffer) { return buffer; }
    static std::uint32_t key_part(std::uint32_t value) { return value; }
    static std::uint32_t key_part(float value) { return std::bit_cast<std::uint32_t>(value); }

    struct Pass {
        Key key;
        std::vector<HardwareExecutor::Command> commands;
        void operator<<(HardwareExecutor::Command command) {
            commands.push_back(std::move(command));
        }
    };
    MechanicsKernel<Args...> kernel_;
    std::vector<Pass> passes_;

public:
    void compile(const char* name, const std::function<void(ocarina::Var<Args>...)>& shader) {
        passes_.clear();
        kernel_.compile(name, shader);
    }

    // The owning pipeline serializes calls. Slots start at zero and advance
    // in recording order. A changed prefix releases the old suffix, including
    // any replaced workspaces. Commands already enqueued retain their owners.
    template<class... Values>
    void record(HardwareExecutor& stream, std::size_t slot, std::uint32_t count, const Values&... values) {
        Key key{count, key_part(values)...};
        if (slot < passes_.size() && passes_[slot].key == key) {
            GpuPerformance::record_dispatch(passes_[slot].commands.size());
        } else {
            if (slot > passes_.size()) throw std::logic_error("Non-contiguous Mechanics pass sequence");
            passes_.erase(passes_.begin() + slot, passes_.end());
            Pass pass{std::move(key), {}};
            kernel_.record(pass, count, values...);
            passes_.push_back(std::move(pass));
        }
        for (const auto& command : passes_[slot].commands) stream << command;
    }
};

}  // namespace Corona::Systems
