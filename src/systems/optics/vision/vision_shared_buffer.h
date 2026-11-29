#pragma once

#include <Horizon.h>

namespace ocarina { class Device; }

namespace Corona::Systems::Vision {

// Both devices reference the dedicated allocation owned by the Vision buffer.
HardwareBuffer import_vision_buffer(ocarina::Device& device, std::uint64_t buffer,
                                 std::size_t count, std::uint32_t stride);

}  // namespace Corona::Systems::Vision
