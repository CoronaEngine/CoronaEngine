#pragma once

#include "dsl/dsl.h"

namespace vision::restir_di {
using namespace ocarina;

// Ocarina round takes ties away from zero. Slang's native round used by DI
// takes ties to even, so truncate only if that first choice is odd and tied.
[[nodiscard]] inline Int round_pixel_component(const Float &value) {
    const Float rounded = ocarina::round(value);
    const Int pixel = cast<int>(rounded);
    return select((pixel & 1) != 0 && abs(value - rounded) == .5f, cast<int>(value), pixel);
}

[[nodiscard]] inline Int2 reprojected_pixel(const Float2 &projected) {
    return make_int2(round_pixel_component(projected.x), round_pixel_component(projected.y));
}
} // namespace vision::restir_di

namespace vision::restir_gi {
using namespace ocarina;

// Consume the mask in ascending order. The order of the FP32 sum matters.
template<typename Visit>
inline void visit_accepted_neighbors(Uint &mask, Visit &&visit) {
    $loop {
        $if(mask == 0u) { $break; };
        const Uint i = ocarina::firstbitlow(mask);
        mask &= mask - 1u;
        visit(i);
    };
}
} // namespace vision::restir_gi
