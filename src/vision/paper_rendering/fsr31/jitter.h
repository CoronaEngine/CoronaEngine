#pragma once

#include <array>
#include <cstdint>

namespace vision::papers {

// The real-time pass uses the engine's 2x scale. FSR 3.1 needs 8 * scale^2 phases.
inline constexpr uint32_t kFsr31Phases = 32;

[[nodiscard]] inline std::array<float, 2> fsr31_jitter(uint32_t frame) noexcept {
    const auto halton = [index = frame % kFsr31Phases + 1](uint32_t base) {
        float f = 1.f, value = 0.f;
        for (uint32_t i = index; i; i /= base) {
            f /= float(base);
            value += f * float(i % base);
        }
        return value - 0.5f;
    };
    return {halton(2), halton(3)};
}

}  // namespace vision::papers
