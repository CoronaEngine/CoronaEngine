#pragma once

#include <Horizon.h>
#include <stdexcept>

namespace Corona::Systems::Vision {

// Share the complete allocation with an engine pass. A sliced view would lose
// its byte offset when bound as a plain HardwareBuffer.
template<class Buffer>
[[nodiscard]] HardwareBuffer shared_vision_buffer(const Buffer& buffer) {
    const auto native = buffer.native();
    if (!native || native.getElementCount() * native.getElementSize() !=
                       uint64_t(buffer.size()) * buffer.element_size())
        throw std::invalid_argument("Vision requires a complete shared buffer");
    return native;
}

}  // namespace Corona::Systems::Vision
