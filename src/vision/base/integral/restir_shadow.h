#pragma once

#include "base/scattering/interaction.h"

namespace vision::restir_shadow {
// Finite shadow rays exclude an absolute endpoint margin. Directional rays use a fixed distance.
inline constexpr float finite_epsilon = 1e-4f;
inline constexpr float directional_distance = 100000.f;

[[nodiscard]] inline RayVar finite_ray(const Float3 &origin, const Float3 &target) noexcept {
    const Float3 segment = target - origin;
    const Float distance = length(segment);
    const Float safe_distance = select(distance > 0.f, distance, 1.f);
    const Float3 direction = select(distance > 0.f, segment / safe_distance, make_float3(0.f, 0.f, 1.f));
    return make_ray(origin, direction, max(0.f, distance - finite_epsilon));
}

// unit_wi is the original sampled direction, independent of the origin offset.
[[nodiscard]] inline RayVar direction_ray(const Float3 &origin, const Float3 &unit_wi) noexcept {
    return make_ray(origin, unit_wi, directional_distance);
}

[[nodiscard]] inline RayVar visibility_ray(const Interaction &it, const Float3 &target,
                                          const Bool &infinite) noexcept {
    const Float3 wi = normalize(target - it.pos);
    const Float3 origin = Interaction::custom_offset_ray_origin(it.pos, it.ng, wi);
    RayVar ray;
    $if(infinite) { ray = direction_ray(origin, wi); }
    $else { ray = finite_ray(origin, target); };
    return ray;
}

}// namespace vision::restir_shadow
