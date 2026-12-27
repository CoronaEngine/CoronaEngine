#pragma once

#include "../rendering.h"

namespace vision::papers {

struct Fsr31View {
    float tan_half_fov_y;
    float aspect;
    float near_plane;
    float far_plane;
    bool reset;
    bool interpolate;
};

class Fsr31 {
   public:
    Fsr31();
    ~Fsr31();

    // Shading change uses a half-resolution resource. Select the same path for rays and resolve.
    [[nodiscard]] static constexpr bool supports(Extent input, bool accumulating = false) noexcept {
        return !accumulating && input.width >= 2 && input.height >= 2;
    }

    // FSR uses 8 * scale^2 Halton samples for the 2x real-time pass.
    static constexpr uint32_t jitter_phases = 32;
    [[nodiscard]] static constexpr std::array<float, 2> jitter(uint32_t frame) noexcept {
        const auto halton = [index = frame % jitter_phases + 1](uint32_t base) {
            float f = 1.f, value = 0.f;
            for (uint32_t i = index; i; i /= base) {
                f /= float(base);
                value += f * float(i % base);
            }
            return value - 0.5f;
        };
        return {halton(2), halton(3)};
    }

    [[nodiscard]] FramePair record(Commands&, const Frame&, Extent display, const Fsr31View&);

   private:
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace vision::papers
