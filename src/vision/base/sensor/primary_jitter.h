#pragma once

#include "base/using.h"
#include <type_traits>

namespace vision {

// One coherent 2x2 lattice for the host camera and the primary-ray kernel.
// Offsets are in render pixels, relative to the pixel center.
template<typename T>
[[nodiscard]] inline auto primary_jitter(const T &frame) noexcept {
    using namespace ocarina;
    const auto x = (frame & 1u) != 0u;
    const auto y = ((frame ^ (frame >> 1u)) & 1u) != 0u;
    if constexpr (std::is_integral_v<T>) {
        return make_float2(x ? .25f : -.25f, y ? -.25f : .25f);
    } else {
        return make_float2(select(x, .25f, -.25f), select(y, -.25f, .25f));
    }
}

// Physical motion does not include sample jitter. Express the current
// receiver on the previous frame's lattice before picking a reservoir.
[[nodiscard]] inline Float2 reservoir_jitter_delta(const Uint &frame, const Bool &enabled) noexcept {
    using namespace ocarina;
    return select(enabled, primary_jitter(frame) - primary_jitter(frame - 1u), make_float2(0.f));
}

}// namespace vision
