#pragma once

#include "resources.h"
#include "dsl/diagnostics/env.h"

namespace ocarina::gpu {

// One slot per pipeline. Its views share a stream and finish each display
// before the next view can reuse the slot.
class PrinterCounter {
    HardwareBuffer staging_;

public:
    // Copy at the original point in the command stream. A regular download
    // would insert a host callback and wait before the final display pass.
    [[nodiscard]] bool enqueue(Stream &stream) {
        const auto &printer = Env::printer();
        if (!printer.enabled() || Env::valid_check() || !printer.buffer().size()) return false;
        if (!staging_) staging_ = HardwareBuffer::readback(sizeof(uint));
        const GpuBuffer<uint> words{printer.buffer()};
        const auto offset = words.offset_in_byte() + words.size_in_byte() - sizeof(uint);
        stream << words.native().copyTo(staging_, offset, 0, sizeof(uint));
        return true;
    }

    // Requires a successful enqueue and the pipeline's normal frame fence.
    [[nodiscard]] uint read_after_sync() const {
        uint count{};
        if (!staging_.copyToData(&count, sizeof(count)))
            throw std::runtime_error("GPU printer counter readback failed");
        return count;
    }
};

} // namespace ocarina::gpu
