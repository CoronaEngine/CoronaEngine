#pragma once

#include "common.h"
#include "base/scattering/material.h"

namespace vision::restir_di {

// Only a diffuse base with a single visible-normal GGX reflection can be
// sampled this way. Coats, transmission and mixtures keep the full RIS estimate.
static const WeightedLobe *single_glossy_layer(const LobeSet &lobes) {
    const WeightedLobe *glossy = nullptr;
    bool diffuse = false, supported = true;
    lobes.for_each([&](const WeightedLobe &lobe) {
        if (dynamic_cast<const DiffuseLobe *>(lobe.get())) {
            diffuse = true;
        } else if (!glossy && lobe->prepared_reflection_pdf()) {
            glossy = &lobe;
        } else supported = false;
    });
    return diffuse && supported ? glossy : nullptr;
}

// Branch 1 is the camera hit. Reflections behind a specular prefix require
// transport through that prefix and stay on the full-BSDF path.
[[nodiscard]] inline Bool primary_receiver(const Context &ctx, const Uint &branch) {
    return !ctx.shared_gi || branch == 1u;
}

inline constexpr float split_roughness = .05f;

// Use the same lobe and material parameters for initial RIS, both directions
// of reuse, and the independent draw, even without denoiser guides.
template<typename Visit>
inline void with_narrow_glossy(const MaterialEvaluator &bsdf, Visit &&visit) {
    bsdf.dispatch([&](const Lobe *root) {
        if (!root->is_multi()) return;
        const auto &lobes = static_cast<const LobeSet &>(*root);
        const auto *glossy = single_glossy_layer(lobes);
        if (!glossy) return;
        SampledSpectrum diffuse{lobes.swl()->dimension()}, specular{lobes.swl()->dimension()};
        Float2 roughness;
        lobes.reuse_material(diffuse, specular, roughness);
        $if(roughness.y <= split_roughness && any(diffuse.vec3() > make_float3(.04f))) {
            visit(*glossy);
        };
    });
}

[[nodiscard]] inline Bool diffuse_proposal(const Context &ctx, const Surface &surface, const MaterialEvaluator &bsdf) {
    Bool eligible = false;
    $if(ctx.split_glossy) {
        with_narrow_glossy(bsdf, [&](const WeightedLobe &) {
            eligible = primary_receiver(ctx, surface.plane_hash);
        });
    };
    return eligible;
}

// The triangle sample includes the emitter geometry term. The material
// evaluator includes the receiver cosine, as in the final shading pass.
[[nodiscard]] inline Float target_weight(const ScatterEval &eval, const TriangleSample &light,
                                         const Bool &base_only, const Float &cosine) {
    // A separately sampled GGX peak must not compete with the diffuse base in RIS.
    // A cosine proposal keeps support for every visible diffuse direction.
    const Float value = luminance(select(base_only, make_float3(abs(cosine)), eval.f.vec3()) * light.radiance);
    return select(value > 0.f && finite(value), value, 0.f);
}

// RTXDI estimates continuous reflection. Compare both directions to the same
// authored frame; a back-side reflection has two negative cosines.
[[nodiscard]] inline Bool reflection_supported(const MaterialEvaluator &bsdf, const Float3 &wo,
                                               const Float3 &wi) {
    const Float3 normal = bsdf.shading_frame().normal();
    return !BxDFFlag::is_specular(bsdf.flag()) && dot(normal, wo) * dot(normal, wi) > 0.f;
}

[[nodiscard]] inline Float reflection_target_weight(const MaterialEvaluator &bsdf, const Float3 &wo,
                                                    const TriangleSample &light, const Bool &base_only) {
    Float target = 0.f;
    $if(reflection_supported(bsdf, wo, light.direction)) {
        target = target_weight(bsdf.evaluate(wo, light.direction, MaterialEvalMode::F), light, base_only,
                               dot(bsdf.shading_frame().normal(), light.direction));
    };
    return target;
}

} // namespace vision::restir_di
