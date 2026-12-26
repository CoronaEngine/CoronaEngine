#pragma once

#include "math/basic_types.h"
#include <cmath>
#include <complex>
#include <cstdint>
#include <numbers>

namespace vision::denoiser {

// One turn per four quadrants. Keep the 24 fractional bits used by the
// frame sequence, including the wrap of the 32-bit phase accumulator.
inline uint32_t phase_bits(uint32_t frame) {
    constexpr auto increment = static_cast<uint32_t>((1u << 24) / std::numbers::phi);
    return frame * increment;
}

inline std::complex<float> quarter_turn(float phase) {
    return std::polar(1.f, ocarina::fract(phase) * std::numbers::pi_v<float> * .5f);
}

inline ocarina::float4 rotation_columns(std::complex<float> unit) {
    const ocarina::float2 axis{unit.real(), unit.imag()};
    return ocarina::make_float4(axis, ocarina::float2{-axis.y, axis.x});
}

}// namespace vision::denoiser
