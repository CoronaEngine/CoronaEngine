//
// Created by Zero on 2023/9/3.
//

#pragma once

#include "math/basic_types.h"
#include "core/stl.h"
#include "dsl/dsl.h"
#include "base/sampler.h"
#include "base/illumination/light.h"
#include "../common.h"
#include "base/using.h"

namespace vision {
struct SurfacePoint {
    array<float, 3> pos{};
    array<float, 3> ng{};
    void set_position(float3 p) noexcept {
        pos[0] = p[0];
        pos[1] = p[1];
        pos[2] = p[2];
    }
    [[nodiscard]] auto position() const noexcept { return make_float3(pos[0], pos[1], pos[2]); }
    void set_normal(float3 n) noexcept {
        ng[0] = n[0];
        ng[1] = n[1];
        ng[2] = n[2];
    }
    [[nodiscard]] auto normal() const noexcept { return make_float3(ng[0], ng[1], ng[2]); }
    [[nodiscard]] auto valid() const noexcept { return ocarina::any(normal() != 0.f); }
};
}// namespace vision

// clang-format off
OC_STRUCT(vision, SurfacePoint, pos, ng) {
    void set_position(Float3 p) noexcept {
        pos.set(p);
    }
    [[nodiscard]] auto position() const noexcept { return pos.as_vec(); }
    void set_normal(Float3 n) noexcept {
        ng.set(n);
    }
    [[nodiscard]] auto normal() const noexcept { return ng.as_vec(); }
    void set(const vision::Interaction &it) noexcept {
        set_position(it.pos);
        set_normal(it.ng);
    }
    [[nodiscard]] auto valid() const noexcept { return ocarina::any(normal() != 0.f);}
};
// clang-format on

namespace vision {
struct GISample {
    SurfacePoint sp{};
    array<float, 3> Lo{};
    float age{};
};
}// namespace vision

OC_STRUCT(vision, GISample, sp, Lo, age) {
    static constexpr EPort p = D;
    [[nodiscard]] Float p_hat(const Float3 &bsdf) const noexcept {
        return ocarina::luminance(Lo.as_vec() * bsdf);
    }
};

namespace vision {
// Host-side snapshot for GI storage diagnostics.
struct GIReservoir {
    static constexpr EPort p = H;
    oc_float<p> weight_sum{};
    oc_float<p> C{};
    oc_float<p> W{};
    GISample sample{};
};
}// namespace vision
