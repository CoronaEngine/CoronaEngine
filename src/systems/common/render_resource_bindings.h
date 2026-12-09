#pragma once

#include <cstdint>
#include <stdexcept>

namespace Corona::Systems::RenderDetail {
inline uint16_t groups8(uint32_t pixels) {
    const auto groups = pixels / 8 + (pixels % 8 != 0);
    if (groups > UINT16_MAX) throw std::length_error("Compute extent exceeds Vulkan dispatch limit");
    return static_cast<uint16_t>(groups);
}
} // namespace Corona::Systems::RenderDetail
