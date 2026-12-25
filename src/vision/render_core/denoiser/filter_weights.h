#pragma once

#include "math/optics.h"
#include "math/util.h"

namespace vision::denoiser {
using namespace ocarina;

inline Uint filter_seed(Uint2 pixel, Uint frame) {
    Uint id = (pixel.y << 16u) | pixel.x;
    return tea(id, frame);
}

// Chord length on the unit sphere, capped at a right angle.
inline Float normal_distance(Float cosine) {
    return sqrt(2.f - 2.f * saturate(cosine));
}

// Invert the isotropic GGX slope CDF P(s) = s^2 / (alpha^2 + s^2).
inline Float cone_slope_squared(Float alpha, Float mass) {
    Float p = saturate(mass);
    return sqr(saturate(alpha)) * p / max(1.f - p, 1e-6f);
}

// For unit normals, 1 - |mean|^2 is the sum of component variances.
// Spread it over the two tangent axes before adding material roughness.
inline Float filtered_roughness(Float roughness, Float3 mean) {
    Float variance = .5f * saturate(1.f - dot(mean, mean));
    return sqrt(saturate(sqr(roughness) + variance));
}

// Map the remaining smooth volume to an area weight. At grazing angles
// bias back towards the reflected ray using the two Schlick factors.
inline Float reflection_weight(Float cosine, Float roughness) {
    Float r = saturate(roughness);
    Float smooth = pow(saturate(1.f - r * r * r), 2.f / 3.f);
    return lerp(sqr(schlick_weight(cosine)), smooth, 1.f);
}

// Interleave the two 2x2 Bayer quadrants, with the fine cell as the
// high digit. A reversed four-bit frame number visits every rank once.
inline Float dither_phase(Uint2 pixel, Uint frame) {
    Uint column = pixel.x ^ pixel.y;
    Uint fine = ((column & 1u) << 1u) | (pixel.y & 1u);
    Uint coarse = (column & 2u) | ((pixel.y >> 1u) & 1u);
    Uint rank = (fine << 2u) | coarse;
    Uint phase = 0u;
    for (uint i = 0; i < 4; ++i)
        phase = (phase << 1u) | ((frame >> i) & 1u);
    return ((rank + phase) & 15u).cast<float>() * .0625f;
}

}// namespace vision::denoiser
