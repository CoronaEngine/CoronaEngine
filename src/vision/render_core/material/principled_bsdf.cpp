//
// Created by Zero on 2025/1/16.
//

#include <algorithm>
#include <utility>
#include "base/import/param_schema.h"
#include "base/scattering/material.h"
#include "base/scattering/gi_principled_parameters.h"
#include "base/scattering/gi_ideal_glass.h"
#include "base/shader_graph/shader_node.h"
#include "base/mgr/scene.h"
#include "base/mgr/pipeline.h"
#include "ltc_sheen_table.h"
#include "material_program_impl.h"
#include "base/scattering/precomputed_table.h"
#include "base/scattering/dielectric_precompute.h"

namespace vision {
using namespace ocarina;

static Float2 principled_alpha(const Float &roughness, const Float &anisotropic) noexcept {
    if (!Function::current()->ray_callable().empty()) {
        Float4 result = invoke_ray_callable(make_float4(roughness, anisotropic, .001f, 0.f));
        return result.xy();
    }
    return material_graph::Module::graph_ggx(roughness, anisotropic);
}

static Float principled_coat_alpha(const Float &roughness) noexcept {
    if (!Function::current()->ray_callable().empty()) {
        Float4 result = invoke_ray_callable(make_float4(roughness, 0.f, 0.f, 1.f));
        return result.x;
    }
    return sqr(roughness);
}

/// reference https://tizianzeltner.com/projects/Zeltner2022Practical/
/// reference https://github.com/tizian/ltc-sheen
class SheenLTC : public Lobe {
protected:
    const SampledWavelengths *swl_{nullptr};
    SampledSpectrum tint_;
    Float alpha_;
    Float a_;
    Float b_;

public:
    enum Mode : int {
        Volumetric,
        Approximate,
    };
    static constexpr const char *Volume = "SheenLTC::Volume";
    static constexpr const char *Approx = "SheenLTC::Approximate";
    static constexpr auto lut_res = 32;

public:
    SheenLTC(Mode mode, const Float &cos_theta, SampledSpectrum tint,
             Float alpha, const SampledWavelengths &swl,
             PartialDerivative<Float3> shading_frame = {})
        : Lobe(std::move(shading_frame)), tint_(std::move(tint)), alpha_(std::move(alpha)), swl_(&swl) {
        Float4 c = fetch_ltc(mode, cos_theta);
        a_ = c.x;
        b_ = c.y;
        tint_ *= c.z;
    }
    static void prepare(Mode mode) {
        const bool volume = mode == Volumetric;
        MaterialLut::instance().load_lut(volume ? Volume : Approx, make_uint2(lut_res), PixelStorage::FLOAT4,
                                         volume ? SheenLTCTableVolume : SheenLTCTableApprox);
    }
    [[nodiscard]] Float4 fetch_ltc(Mode mode, const Float &cos_theta) {
        const char *name = mode == Volumetric ? Volume : Approx;
        return MaterialLut::instance().sample(name, 4, make_float2(cos_theta, alpha_)).as_vec4();
    }
    [[nodiscard]] SampledSpectrum albedo(const Float &cos_theta) const noexcept override {
        return tint_;
    }
    [[nodiscard]] Uint flag() const noexcept override { return BxDFFlag::GlossyRefl; }

    [[nodiscard]] ScatterEval evaluate_local_impl(const Float3 &wo, const Float3 &wi,
                                                  MaterialEvalMode mode, const Uint &flag,
                                                  TransportMode tm) const noexcept override {
        ScatterEval ret{*swl_};
        Float cos_theta_o = cos_theta(wo);
        Float cos_theta_i = cos_theta(wi);

        Float ltc_value = eval_ltc(wi);
        ret.f = ltc_value * tint_ / cos_theta_i;
        ret.pdfs = ltc_value;
        ret.f = select(cos_theta_i < 0 || cos_theta_o < 0, 0.f, ret.f);
        return ret;
    }

    /**
     *     [[1/a    0      -b/a   ]
     * M =  [0      1/a     0     ]
     *      [0      0       1     ]]
     * @param v
     * @return
     */
    [[nodiscard]] Float3 M(const Float3 &v) const noexcept {
        return make_float3(v.x / a_ - v.z * b_ / a_,
                           v.y / a_,
                           v.z);
    }

    /**
     *          [[a    0    b   ]
     * M^{-1} =  [0    a    0   ]
     *           [0    0    1   ]]
     * @param v
     * @return
     */
    [[nodiscard]] Float3 inv_M(const Float3 &v) const noexcept {
        return make_float3(a_ * v.x + b_ * v.z,
                           a_ * v.y,
                           v.z);
    }

    [[nodiscard]] SampledDirection sample_wi_local_impl(const Float3 &wo, const Uint &flag,
                                                        TSampler &sampler) const noexcept override {

        Float3 wi = square_to_cosine_hemisphere(sampler->next_2d());
        wi = M(wi);
        SampledDirection sd;
        sd.wi = normalize(wi);
        return sd;
    }

    [[nodiscard]] Float eval_ltc(Float3 wi) const noexcept {
        wi = inv_M(wi);
        Float length = ocarina::length(wi);
        wi /= length;
        Float det = sqr(a_);
        Float jacobian = det / (length * length * length);
        return cosine_hemisphere_PDF(cos_theta(wi)) * jacobian;
    }
    [[nodiscard]] const SampledWavelengths *swl() const override { return swl_; }
};

class CoatLobe : public MicrofacetLobe {
public:
    using MicrofacetLobe::MicrofacetLobe;

    static constexpr float ior_lower = 1.003;
    static constexpr float ior_upper = 4.f;
    static constexpr const char *lut_name = "CoatLobe::lut";
    static constexpr uint lut_res = 32;
    static void prepare() {
        MaterialLut::instance().load_lut(lut_name, make_uint3(lut_res),
                                         PixelStorage::FLOAT1,
                                         addressof(CoatLobe_Table));
    }

    /// for precompute begin
    static constexpr const char *name = "CoatLobe";
    static UP<CoatLobe> create_for_precompute(const SampledWavelengths &swl) noexcept {
        SP<Fresnel> fresnel = make_shared<FresnelDielectric>(SampledSpectrum(swl, 1.5f), swl);
        SP<GGXMicrofacet> microfacet = make_shared<GGXMicrofacet>(make_float2(alpha_lower), true);
        UP<MicrofacetReflection> refl = make_unique<MicrofacetReflection>(SampledSpectrum::one(swl.dimension()),
                                                                          swl, microfacet);
        return make_unique<CoatLobe>(fresnel, ocarina::move(refl), SurfaceData::Glossy);
    }
    void from_ratio_z(ocarina::Float z) noexcept override {
        Float ior = lerp(z, ior_lower, ior_upper);
        fresnel_->set_eta(SampledSpectrum(bxdf()->swl(), ior));
    }

    [[nodiscard]] Float to_ratio_z() const noexcept override {
        Float ior = fresnel_->eta().average();
        return inverse_lerp(ior, ior_lower, ior_upper);
    }
    /// for precompute end

    [[nodiscard]] SampledSpectrum albedo(const Float &cos_theta) const noexcept override {
        Float x = to_ratio_x();
        Float z = to_ratio_z();
        Float3 uvw = make_float3(x, cos_theta, z);
        Float s = MaterialLut::instance().sample(lut_name, 1, uvw).as_scalar();
        SampledSpectrum ret = s * bxdf()->albedo(cos_theta);
        return ret;
    }
};

class SpecularLobe : public MicrofacetLobe {
public:
    using MicrofacetLobe::MicrofacetLobe;

    static constexpr const char *lut_name = "SpecularLobe::lut";
    static constexpr uint lut_res = 32;

    static void prepare() {
        MaterialLut::instance().load_lut(lut_name, make_uint3(lut_res),
                                         PixelStorage::FLOAT1,
                                         addressof(SpecularLobe_Table));
    }

    /// for precompute begin
    static constexpr const char *name = "SpecularLobe";
    static UP<SpecularLobe> create_for_precompute(const SampledWavelengths &swl) noexcept {
        SampledSpectrum f0 = SampledSpectrum(make_float3(0.04));
        SampledSpectrum f90 = SampledSpectrum(make_float3(1));
        SP<Fresnel> fresnel_schlick = make_shared<FresnelSchlick>(f0, 1.5f, swl);
        SP<GGXMicrofacet> microfacet = make_shared<GGXMicrofacet>(0.00f, 0.0f, true);
        UP<MicrofacetBxDF> bxdf = make_unique<MicrofacetReflection>(SampledSpectrum::one(swl), swl, microfacet);
        return make_unique<SpecularLobe>(fresnel_schlick, std::move(bxdf), SurfaceData::Glossy);
    }
    void from_ratio_z(ocarina::Float z) noexcept override {
        Float ior = schlick_ior_from_F0(Pow<4>(z));
        fresnel_->set_eta(SampledSpectrum(1, ior));
    }
    /// for precompute end

    [[nodiscard]] Float to_ratio_z() const noexcept override {
        Float ior = fresnel_->eta().average();
        return ior_to_ratio_z(ior);
    }

    [[nodiscard]] SampledSpectrum albedo(const Float &cos_theta) const noexcept override {
        Float x = to_ratio_x();
        Float z = to_ratio_z();
        Float3 uvw = make_float3(x, cos_theta, z);
        Float s = MaterialLut::instance().sample(lut_name, 1, uvw).as_scalar();
        SampledSpectrum f0 = fresnel<FresnelSchlick>()->F0();
        SampledSpectrum ret = lerp(s, f0, SampledSpectrum::one(*swl())) * bxdf()->albedo(cos_theta);
        return ret;
    }
};

[[nodiscard]] inline SampledSpectrum layering_weight(const SampledSpectrum &layer_albedo,
                                                     const SampledSpectrum &weight) noexcept {
    SampledSpectrum tmp = safe_div(layer_albedo, weight);
    Float max_comp = tmp.max();
    return weight * saturate(1 - max_comp);
}

[[nodiscard]] inline BSDFSample gi_ideal_metallic_branch(const SampledWavelengths &swl,
                                                       const Float3 &wo,
                                                       const SampledSpectrum &weight) noexcept {
    BSDFSample ret{swl};
    ret.wi = make_float3(-wo.x, -wo.y, wo.z);
    $if(abs_cos_theta(ret.wi) >= 1e-6f) {
        ret.eval.f = weight / abs_cos_theta(ret.wi);
        ret.eval.pdfs = 1.f;
        ret.eval.flags = BxDFFlag::SpecRefl;
        ret.stable_lobe_index = StableLobes::reflection_index;
    };
    return ret;
}

// GI Build and Fill must use the same discrete measure for pure mirrors.
// The ordinary NearSpec GGX closure remains unchanged outside the GI scope.
class GIIdealMetallicLobe final : public MetallicLobe {
private:
    Bool ideal_;

protected:
    [[nodiscard]] ScatterEval evaluate_local_impl(const Float3 &wo, const Float3 &wi,
                                                  MaterialEvalMode mode, const Uint &flags,
                                                  TransportMode tm) const noexcept override {
        ScatterEval ret{*swl()};
        $if(!ideal_) { ret = MetallicLobe::evaluate_local_impl(wo, wi, mode, flags, tm); };
        return ret;
    }

public:
    GIIdealMetallicLobe(const SP<Fresnel> &fresnel, UP<MicrofacetBxDF> reflection,
                        const Uint &flag, const Bool &ideal, const ShadingFrame &frame)
        : MetallicLobe(fresnel, std::move(reflection), flag, frame), ideal_(ideal) {}
    VS_MAKE_LOBE_ASSIGNMENT(GIIdealMetallicLobe)
    [[nodiscard]] bool supports_prepared_local_evaluation() const noexcept override { return false; }
    [[nodiscard]] const MicrofacetReflection *prepared_reflection_pdf() const noexcept override { return nullptr; }
    [[nodiscard]] Uint flag() const noexcept override {
        return select(ideal_, Uint{BxDFFlag::SpecRefl}, MetallicLobe::flag());
    }
    [[nodiscard]] Bool supports_stable_reflection(const Float3 &wo) const noexcept override { return ideal_; }
    [[nodiscard]] BSDFSample sample_delta_local(const Float3 &wo, TSampler &sampler) const noexcept override {
        BSDFSample ret{*swl()};
        $if(ideal_) { ret = gi_ideal_metallic_branch(*swl(), wo, albedo(abs_cos_theta(wo))); };
        return ret;
    }
    [[nodiscard]] StableLobes eval_stable_lobes(const Float3 &wo) const noexcept override {
        StableLobes ret{*swl()};
        $if(ideal_) {
            ret.has_stochastic_remainder = false;
            auto sample = gi_ideal_metallic_branch(*swl(), wo, albedo(abs_cos_theta(wo)));
            auto &branch = ret.lobes[StableLobes::reflection_index];
            $if(sample.valid()) {
                branch.wi = sample.wi;
                branch.probability = sample.eval.pdf();
                branch.weight = sample.eval.f * abs_cos_theta(sample.wi);
                branch.valid = true;
            };
        };
        return ret;
    }
    void reuse_material(SampledSpectrum &diffuse, SampledSpectrum &specular,
                        Float2 &roughness) const noexcept override {
        MetallicLobe::reuse_material(diffuse, specular, roughness);
        roughness = select(ideal_, make_float2(0.f), roughness);
    }
};

// Created only by the lexical GI material path. Mixed and rough closures keep
// the complete Corona dielectric; only complete ideal glass changes measure.
class GIIdealDielectricLobe final : public DielectricLobe {
private:
    Bool ideal_;

protected:
    [[nodiscard]] ScatterEval evaluate_local_impl(const Float3 &wo, const Float3 &wi,
                                                  MaterialEvalMode mode, const Uint &flags,
                                                  TransportMode tm) const noexcept override {
        return evaluate_local_impl(wo, wi, mode, flags, tm, nullptr);
    }
    [[nodiscard]] ScatterEval evaluate_local_impl(const Float3 &wo, const Float3 &wi,
                                                  MaterialEvalMode mode, const Uint &flags,
                                                  TransportMode tm, Float *eta) const noexcept override {
        ScatterEval ret{*swl()};
        $if(!ideal_) { ret = DielectricLobe::evaluate_local_impl(wo, wi, mode, flags, tm, eta); };
        return ret;
    }

public:
    GIIdealDielectricLobe(const SP<Fresnel> &fresnel, const SP<Microfacet<D>> &microfacet,
                          SampledSpectrum color, const Uint &flag, const Bool &ideal,
                          const ShadingFrame &frame)
        : DielectricLobe(fresnel, microfacet, std::move(color), false, flag, frame), ideal_(ideal) {}
    VS_MAKE_LOBE_ASSIGNMENT(GIIdealDielectricLobe)
    [[nodiscard]] bool supports_prepared_local_evaluation() const noexcept override { return false; }
    [[nodiscard]] Uint flag() const noexcept override {
        return select(ideal_, Uint{BxDFFlag::SpecRefl | BxDFFlag::SpecTrans}, Uint{SurfaceData::Glossy});
    }
    [[nodiscard]] BSDFSample sample_delta_local(const Float3 &wo, TSampler &sampler) const noexcept override {
        BSDFSample ret{*swl()};
        Float eta = fresnel_->eta()[0u];
        Float F = fresnel_dielectric(abs_cos_theta(wo), eta);
        Float selector = sampler->next_1d();
        $if(ideal_) {
            $if(selector < F) { ret = gi_ideal_glass_branch(*swl(), wo, eta, kt_, false); }
            $else { ret = gi_ideal_glass_branch(*swl(), wo, eta, kt_, true); };
        };
        return ret;
    }
    [[nodiscard]] StableLobes eval_stable_lobes(const Float3 &wo) const noexcept override {
        StableLobes ret{*swl()};
        $if(ideal_) {
            ret.has_stochastic_remainder = false;
            Float eta = fresnel_->eta()[0u];
            for (uint k = 0u; k < 2u; ++k) {
                auto sample = gi_ideal_glass_branch(*swl(), wo, eta, kt_, k == StableLobes::transmission_index);
                auto &branch = ret.lobes[k];
                $if(sample.valid()) {
                    branch.wi = sample.wi;
                    branch.probability = sample.eval.pdf();
                    branch.weight = sample.eval.f * abs_cos_theta(sample.wi);
                    branch.eta = sample.eta;
                    branch.valid = true;
                };
            }
        };
        return ret;
    }
    void reuse_material(SampledSpectrum &diffuse, SampledSpectrum &specular,
                        Float2 &roughness) const noexcept override {
        DielectricLobe::reuse_material(diffuse, specular, roughness);
        roughness = select(ideal_, make_float2(0.f), roughness);
    }
    [[nodiscard]] SampledSpectrum albedo(const Float &cos_theta) const noexcept override {
        auto result = DielectricLobe::albedo(cos_theta);
        $if(ideal_) {
            Float F = fresnel_dielectric(abs(cos_theta), fresnel_->eta()[0u]);
            result = F + kt_.map([](const Float &v) { return sqrt(max(v, 0.f)); }) * (1.f - F);
        };
        return result;
    }
};

// Keep the ordinary layered BSDF intact. Only a pure, near-delta base lobe
// can replace the stochastic camera prefix with enumerated stable branches.
class PrincipledLobeSet final : public LobeSet {
private:
    Uint stable_lobe_{InvalidUI32};
    optional<Bool> ideal_glass_{};

protected:
    [[nodiscard]] uint64_t compute_topology_hash() const noexcept override {
        return hash64(LobeSet::compute_topology_hash(), string{"PrincipledLobeSet"});
    }

public:
    PrincipledLobeSet(Lobes lobes, Uint stable_lobe, optional<Bool> ideal_glass = {})
        : LobeSet(std::move(lobes)), stable_lobe_(std::move(stable_lobe)), ideal_glass_(std::move(ideal_glass)) {}
    VS_MAKE_LOBE_ASSIGNMENT(PrincipledLobeSet)

    [[nodiscard]] Uint flag() const noexcept override {
        // A smooth coat and smooth base can both report NearSpec. Their union
        // still needs stochastic sampling unless a stable branch was selected.
        Uint fallback = LobeSet::flag();
        fallback = select(fallback == SurfaceData::NearSpec, SurfaceData::Glossy, fallback);
        if (ideal_glass_) {
            return select(*ideal_glass_, Uint{BxDFFlag::SpecRefl | BxDFFlag::SpecTrans},
                          select(stable_lobe_ != InvalidUI32, Uint{BxDFFlag::SpecRefl}, fallback));
        }
        return select(stable_lobe_ != InvalidUI32, SurfaceData::NearSpec, fallback);
    }

    [[nodiscard]] Bool supports_stable_reflection(const Float3 &wo) const noexcept override {
        Bool ret = false;
        for_each([&](const WeightedLobe &lobe, uint index) {
            if (dynamic_cast<const MetallicLobe *>(lobe.get())) {
                ret |= stable_lobe_ == index && lobe->supports_stable_reflection(wo);
            }
        });
        return ret;
    }

    [[nodiscard]] StableLobes eval_stable_lobes(const Float3 &wo) const noexcept override {
        StableLobes ret{*swl()};
        for_each([&](const WeightedLobe &lobe, uint index) {
            if (dynamic_cast<const MetallicLobe *>(lobe.get()) ||
                dynamic_cast<const DielectricLobe *>(lobe.get())) {
                $if(stable_lobe_ == index) {
                    // All Principled children share the evaluator's delta frame.
                    ret = lobe->eval_stable_lobes(wo);
                    for (auto &branch : ret.lobes) { branch.weight *= lobe.weight(); }
                };
            }
        });
        return ret;
    }

    [[nodiscard]] BSDFSample sample_delta_local(const Float3 &wo, TSampler &sampler) const noexcept override {
        BSDFSample ret{*swl()};
        for_each([&](const WeightedLobe &lobe, uint index) {
            if (dynamic_cast<const MetallicLobe *>(lobe.get()) ||
                dynamic_cast<const DielectricLobe *>(lobe.get())) {
                $if(stable_lobe_ == index) {
                    ret = lobe->sample_delta_local(wo, sampler);
                    // Physical scaling differs from the normalized sampling weight.
                    ret.eval.f *= lobe.weight();
                };
            }
        });
        return ret;
    }
};

/**
 Example material JSON:
 {
     "type" : "principled_bsdf",
     "name" : "MatPrincipledBSDF",
     "param" : {
         "color" : { "channels" : "xyz", "node" : { "type" : "number", "param" : { "value" : [1.0, 1.0, 1.0] } } },
         "metallic" : { "channels" : "x", "node" : { "type" : "number", "param" : { "value" : 0.0 } } },
         "ior" : { "channels" : "x", "node" : { "type" : "number", "param" : { "value" : 1.5 } } },
         "roughness" : { "channels" : "x", "node" : { "type" : "number", "param" : { "value" : 0.5 } } },
         "spec_tint" : { "channels" : "xyz", "node" : { "type" : "number", "param" : { "value" : [1.0, 1.0, 1.0] } } },
         "anisotropic" : { "channels" : "x", "node" : { "type" : "number", "param" : { "value" : 0.0 } } },
         "opacity" : { "channels" : "x", "node" : { "type" : "number", "param" : { "value" : 1.0 } } },
         "sheen_weight" : { "channels" : "x", "node" : { "type" : "number", "param" : { "value" : 0.0 } } },
         "sheen_roughness" : { "channels" : "x", "node" : { "type" : "number", "param" : { "value" : 0.5 } } },
         "sheen_tint" : { "channels" : "xyz", "node" : { "type" : "number", "param" : { "value" : [1.0, 1.0, 1.0] } } },
         "coat_weight" : { "channels" : "x", "node" : { "type" : "number", "param" : { "value" : 0.0 } } },
         "coat_roughness" : { "channels" : "x", "node" : { "type" : "number", "param" : { "value" : 0.2 } } },
         "coat_ior" : { "channels" : "x", "node" : { "type" : "number", "param" : { "value" : 1.5 } } },
         "coat_tint" : { "channels" : "xyz", "node" : { "type" : "number", "param" : { "value" : [1.0, 1.0, 1.0] } } },
         "subsurface_weight" : { "channels" : "x", "node" : { "type" : "number", "param" : { "value" : 0.3 } } },
         "subsurface_radius" : { "channels" : "xyz", "node" : { "type" : "number", "param" : { "value" : [1.0, 1.0, 1.0] } } },
         "subsurface_scale" : { "channels" : "x", "node" : { "type" : "number", "param" : { "value" : 0.2 } } },
         "transmission_weight" : { "channels" : "x", "node" : { "type" : "number", "param" : { "value" : 0.0 } } }
     },
     "node_tab" : {}
 }
 */
class PrincipledBSDF final : public Material, public gi_principled::ReceiverLayers, public MaterialProgram {
    material_graph::Program program_;
public:
#define VS_MAKE_LOBE_TYPE(Type) E##Type
#define VS_MAKE_LOBE_NAME(Type) #Type
#define VS_MAKE_LOBE_TYPES(...)                                             \
    enum LobeType : uint8_t {                                               \
        MAP_LIST(VS_MAKE_LOBE_TYPE, ##__VA_ARGS__),                         \
        Count                                                               \
    };                                                                      \
    static constexpr std::array<const char *, LobeType::Count> LobeName = { \
        MAP_LIST(VS_MAKE_LOBE_NAME, ##__VA_ARGS__)};

    VS_MAKE_LOBE_TYPES(Sheen, Coat, Metallic, Trans, Spec, Diffuse)
#undef VS_MAKE_LOBE_TYPE
#undef VS_MAKE_LOBE_NAME
#undef VS_MAKE_LOBE_TYPES

private:
    float alpha_threshold_{0.022};
    bool two_sided_{false};

// X-macro table: (name, default_value, tag, extra, dim, required)
// 'extra' is applied after VS_INIT_SLOT, e.g. .set_range(...)
#define PRINCIPLED_SLOTS(X)                                              \
    X(color, make_float3(1.f), Albedo, , 3u, false)                      \
    X(metallic, 0.f, Number, , 1u, false)                                \
    X(ior, 1.5f, Number, .set_range(1.01, 20.f), 1u, false)              \
    X(roughness, 0.5f, Number, .set_range(0.0001f, 1.f), 1u, false)      \
    X(spec_tint, make_float3(1.f), Albedo, , 3u, false)                  \
    X(anisotropic, 0.f, Number, , 1u, false)                             \
    X(opacity, 1.f, Number, .set_range(0.f, 1.f), 1u, false)             \
    X(sheen_weight, 0.f, Number, , 1u, false)                            \
    X(sheen_roughness, 0.5f, Number, , 1u, false)                        \
    X(sheen_tint, make_float3(1.f), Albedo, , 3u, false)                 \
    X(coat_weight, 0.f, Number, , 1u, false)                             \
    X(coat_roughness, 0.2f, Number, .set_range(0.0001f, 1.f), 1u, false) \
    X(coat_ior, 1.5f, Number, .set_range(1.01, 4.f), 1u, false)          \
    X(coat_tint, make_float3(1.f), Albedo, , 3u, false)                  \
    X(subsurface_weight, 0.3f, Number, , 1u, false)                      \
    X(subsurface_radius, make_float3(1.f), Number, , 3u, false)          \
    X(subsurface_scale, 0.2f, Number, , 1u, false)                       \
    X(transmission_weight, 0.f, Number, , 1u, false)

#define PRINCIPLED_DECLARE_SLOT_(name, val, tag, extra, dim, required) VS_MAKE_SLOT(name)
    PRINCIPLED_SLOTS(PRINCIPLED_DECLARE_SLOT_)
#undef PRINCIPLED_DECLARE_SLOT_

    [[nodiscard]] static const ParamSchema &param_schema() noexcept {
        static const ParamSchema schema = [] {
            ParamSchema ret;
#define PRINCIPLED_REGISTER_PARAM_(name, val, tag, extra, dim, required) ret.add_slot(#name, tag, dim, required);
            PRINCIPLED_SLOTS(PRINCIPLED_REGISTER_PARAM_)
#undef PRINCIPLED_REGISTER_PARAM_
            ret.add_plain("runtime_graph", ParamType::Bool);
            ret.add_plain("two_sided", ParamType::Bool);
            ret.add_plain("alpha_mode", ParamType::String);
            ret.add_plain("alpha_cutoff", ParamType::Float);
            ret.add_plain("has_base_texture", ParamType::Bool);
            ret.add_plain("workflow", ParamType::String);
            ret.add_plain("glossiness_factor", ParamType::Float);
            return ret;
        }();
        return schema;
    }

    SheenLTC::Mode sheen_mode_{SheenLTC::Approximate};
    std::array<bool, LobeType::Count> switches_{[] {
        std::array<bool, LobeType::Count> ret{};
        for (bool &elm : ret) { elm = true; }
        return ret;
    }()};

protected:
    [[nodiscard]] uint64_t compute_topology_hash() const noexcept override {
        if (programmed()) return hash64(string{"PrincipledProgram.v2"}, static_cast<uint>(program_.profile()));
        uint64_t ret = Material::compute_topology_hash();
        ret = hash64(ret, switches_, two_sided_);
        return ret;
    }

    [[nodiscard]] uint64_t compute_hash() const noexcept override {
        return hash64(Material::compute_hash(), two_sided_, parameters_);
    }

    VS_MAKE_MATERIAL_EVALUATOR(PrincipledLobeSet)

public:
    VS_MAKE_PLUGIN_NAME_FUNC
    PrincipledBSDF() = default;

    explicit PrincipledBSDF(const MaterialDesc &desc)
        : Material(desc), two_sided_(desc["two_sided"].as_bool(false)) {}

    [[nodiscard]] uint compiled_lobe_count() const noexcept override {
        return static_cast<uint>(std::count(switches_.begin(), switches_.end(), true));
    }

    [[nodiscard]] bool uses_sheen_or_coat() const noexcept override {
        return switches_[ESheen] || switches_[ECoat];
    }

    bool programmed() const noexcept override { return program_.enabled(); }
    Float4 program_normal(const Interaction &it) const noexcept override {
        Float4 n = make_float4(0.f);
        if (program_.profile() != material_graph::Profile::Graph) return n;
        Uint4 meta = *program_.record().program;
        $if(meta.z != 0u) { n = program_.evaluate(it.uv).normal; };
        return n;
    }
    Float program_alpha(const Interaction &it) const noexcept override {
        return program_.opacity(it.uv);
    }
    void encode(RegistrableManaged<buffer_ty> &data) const noexcept override {
        if (programmed()) program_.encode(data, Global::instance().pipeline()->device());
        else Material::encode(data);
    }
    uint compacted_size() const noexcept override {
        return programmed() ? program_.record().compacted_size() : Material::compacted_size();
    }
    uint alignment() const noexcept override {
        return programmed() ? program_.record().alignment() : Material::alignment();
    }
    uint cal_offset(uint prev) const noexcept override {
        return programmed() ? program_.record().cal_offset(prev) : Material::cal_offset(prev);
    }
    bool has_device_value() const noexcept override {
        return programmed() ? program_.record().has_device_value() : Material::has_device_value();
    }
    void invalidate() const noexcept override {
        return programmed() ? program_.record().invalidate() : Material::invalidate();
    }
    void after_decode() const noexcept override {
        return programmed() ? program_.record().after_decode() : Material::after_decode();
    }
    void decode(const DataAccessor *da) const noexcept override {
        return programmed() ? program_.record().decode(da) : Material::decode(da);
    }
    void decode(const DynamicArray<buffer_ty> &array) const noexcept override {
        return programmed() ? program_.record().decode(array) : Material::decode(array);
    }

    void initialize_slots(const vision::Material::Desc &desc) noexcept override {
        Material::initialize_slots(desc);
        const ParamSchema &schema = param_schema();
        validate_params(desc, schema);
#define PRINCIPLED_INIT_SLOT_(name, val, tag, extra, dim, required) VS_INIT_SLOT(name, val, tag) extra;
        PRINCIPLED_SLOTS(PRINCIPLED_INIT_SLOT_)
#undef PRINCIPLED_INIT_SLOT_
        if (desc["runtime_graph"].as_bool(false)) {
            try {
                program_.build(*this, *Global::instance().pipeline(), two_sided_);
            } catch (const std::exception &e) {
                OC_WARNING("Material graph requires specialization: {}", e.what());
            }
        }
        update_switches();
    }

    void prepare() noexcept override {
        CoatLobe::prepare();
        if (switches_[ESheen]) {
            SheenLTC::prepare(sheen_mode_);
        }
        SpecularLobe::prepare();
        DielectricLobe::prepare();
        MetallicLobe::prepare();
    }

    void update_switches() noexcept {
        if (programmed()) {
            using material_graph::Profile;
            const auto path = program_.profile();
            const bool graph = path == Profile::Graph;
            switches_[ESheen] = graph;
            switches_[ECoat] = graph || path == Profile::Layered;
            switches_[EMetallic] = graph || path == Profile::Layered || path == Profile::Metal;
            switches_[ETrans] = graph || path == Profile::Glass || path == Profile::Translucent;
            switches_[ESpec] = switches_[EDiffuse] = path != Profile::Metal && path != Profile::Glass;
            return;
        }
        // Only numeric leaves prove an exact value. Uniform graph averages need
        // not implement the graph's operation, and texture averages prove nothing.
        const auto is_value = [](const ShaderNodeSlot &slot, float value) {
            if (!slot || (slot->impl_type() != "number" && slot->impl_type() != "constant")) {
                return false;
            }
            // Require every leaf component to agree, including named outputs
            // which bypass the slot's swizzle during shader evaluation.
            const auto values = slot->average();
            return !values.empty() && std::all_of(values.begin(), values.end(),
                                                  [value](float v) { return v == value; });
        };
        const auto previous = switches_;
        const bool opaque = is_value(transmission_weight_, 0.f);
        // One-sided back faces have front_factor=0, hence effective metallic=0.
        const bool metal_only = two_sided_ && opaque && is_value(metallic_, 1.f);
        switches_[ESheen] = !is_value(sheen_weight_, 0.f);
        switches_[ECoat] = !is_value(coat_weight_, 0.f);
        switches_[EMetallic] = !is_value(metallic_, 0.f);
        switches_[ETrans] = !opaque;
        switches_[ESpec] = switches_[EDiffuse] = !metal_only && !is_value(transmission_weight_, 1.f);
        if (previous != switches_) {
            reset_topology_hash();
            reset_hash();
        }
    }

    template<typename TLobe>
    [[nodiscard]] PrecomputedLobeTable precompute_lobe() const noexcept {
        return Material::precompute_lobe<TLobe>(make_uint3(TLobe::lut_res));
    }

    [[nodiscard]] vector<PrecomputedLobeTable> precompute() const noexcept override {
        vector<PrecomputedLobeTable> ret;
        ret.push_back(Material::precompute_lobe<PureReflectionLobe>(
            make_uint3(uint2(PureReflectionLobe::lut_res), 1u)));
        ret.push_back(precompute_lobe<DielectricLobePrecompute>());
        ret.push_back(precompute_lobe<DielectricLobeInvPrecompute>());
        ret.push_back(precompute_lobe<SpecularLobe>());
        ret.push_back(precompute_lobe<CoatLobe>());
        return ret;
    }
    [[nodiscard]] ShadingFrame material_frame(const Interaction &it, const SampledWavelengths &swl,
                                               const optional<material_graph::Parameters> &p) const noexcept {
        if (gi_principled::reading()) return it.shading;
        if (!p) return compute_shading_frame(it, swl);
        if (program_.profile() != material_graph::Profile::Graph) return it.shading;
        return material_detail::apply_program_normal(it, p->normal);
    }

    [[nodiscard]] UP<Lobe> create_lobe_set(const Interaction &it, const SampledWavelengths &swl) const noexcept override {
        if (gi_principled::reading() || gi_principled::writing()) return create_gi_lobe_set(it, swl);
        optional<material_graph::Parameters> p;
        if (programmed()) p.emplace(program_.evaluate(it.uv));
        ShadingFrame shading_frame = material_frame(it, swl, p);
        Float transmission = (p ? Float{p->optics.z} : transmission_weight_.evaluate(it, swl)->as_scalar());
        Float cos_theta = dot(it.wo, it.ng);
        Float front_factor = cast<float>(cos_theta > 0.f);
        if (programmed() || two_sided_) {
            // Two-sided reflection applies to opaque surfaces only. Keep the
            // geometric normal and transmissive interfaces unchanged so eta,
            // ray offsets and one-sided emission retain their original meaning.
            Bool opaque = transmission <= 0.f;
            if (programmed()) opaque &= (*program_.record().surface).z > .5f;
            Float side = select(opaque && dot(it.wo, shading_frame.normal()) < 0.f, -1.f, 1.f);
            shading_frame.y *= side;
            shading_frame.z *= side;
            shading_frame.dn_du *= side;
            shading_frame.dn_dv *= side;
            front_factor = select(opaque, 1.f, front_factor);
            cos_theta = select(opaque, abs(cos_theta), cos_theta);
        }
        const_cast<Interaction &>(it).shading = shading_frame;
        LobeSet::Lobes lobes;
        auto &env = ocarina::Env::instance();
        const auto *base = env.has(gi_principled::DirectBaseKey) ? &env.get<Float4>(gi_principled::DirectBaseKey) : nullptr;
        const auto *spec = env.has(gi_principled::DirectSpecularKey) ? &env.get<Float4>(gi_principled::DirectSpecularKey) : nullptr;
        SampledSpectrum color = base ? SampledSpectrum{base->xyz()} : (p ? spectrum()->decode_to_albedo(p->base.xyz(), swl).sample : color_.eval_albedo_spectrum(it, swl).sample);
        DynamicArray<float> iors = (p ? DynamicArray<float>{1u, Float{p->optics.x}} : ior_.evaluate(it, swl).array);
        Float ior = iors.as_scalar();
        Float roughness = ocarina::clamp(base ? Float{base->w} : (p ? Float{p->base.w} : roughness_.evaluate(it, swl)->as_scalar()), 0.0001f, 1.f);
        Float anisotropic = (p ? Float{p->optics.y} : anisotropic_.evaluate(it, swl)->as_scalar());
        SampledSpectrum specular_tint = spec ? SampledSpectrum{spec->xyz()} : (p ? spectrum()->decode_to_albedo(p->spec.xyz(), swl).sample : spec_tint_.eval_albedo_spectrum(it, swl).sample);

        Float2 alpha = principled_alpha(roughness, anisotropic);

        Float alpha_min = min(alpha.x, alpha.y);
        Uint flag = select(alpha_min < alpha_threshold_, SurfaceData::NearSpec, SurfaceData::Glossy);

        SP<GGXMicrofacet> microfacet = make_shared<GGXMicrofacet>(alpha.x, alpha.y);

        SampledSpectrum weight = SampledSpectrum::one(swl.dimension());
        Bool stable_layers = true;
        Float metallic = 0.f;
        Uint stable_lobe = InvalidUI32;

        if (switches_[ESheen]) {
            outline("principled sheen", [&] {
                SampledSpectrum sheen_tint = (p ? spectrum()->decode_to_albedo(p->sheen.xyz(), swl).sample : sheen_tint_.eval_albedo_spectrum(it, swl).sample);
                Float sheen_weight = (p ? Float{p->sheen.w} : sheen_weight_.evaluate(it, swl)->as_scalar()) * front_factor;
                stable_layers &= sheen_weight == 0.f;
                Float sheen_roughness = (p ? Float{p->surface.x} : sheen_roughness_.evaluate(it, swl)->as_scalar());
                UP<SheenLTC> sheen_ltc = make_unique<SheenLTC>(sheen_mode_, cos_theta,
                                                               sheen_tint * sheen_weight * weight,
                                                               sheen_roughness, swl, shading_frame);
                SampledSpectrum sheen_albedo = sheen_ltc->albedo(cos_theta);
                WeightedLobe sheen_lobe(sheen_albedo.average(), std::move(sheen_ltc));
                if (programmed()) sheen_lobe.weight() = cast<float>(sheen_weight != 0.f);
                lobes.push_back(std::move(sheen_lobe));
                weight = layering_weight(sheen_albedo, weight);
            });
        }
        if (switches_[ECoat]) {
            outline("principled coat", [&] {
                Float cc_weight = (p ? Float{p->coat.w} : coat_weight_.evaluate(it, swl)->as_scalar()) * front_factor;
                stable_layers &= cc_weight == 0.f;
                Float cc_roughness = clamp((p ? Float{p->surface.y} : coat_roughness_.evaluate(it, swl)->as_scalar()), 0.0001f, 1.f);
                cc_roughness = principled_coat_alpha(cc_roughness);
                Uint flag = select(cc_roughness < alpha_threshold_, SurfaceData::NearSpec, SurfaceData::Glossy);
                Float cc_ior = (p ? Float{p->optics.w} : coat_ior_.evaluate(it, swl)->as_scalar());
                SampledSpectrum cc_tint = (p ? spectrum()->decode_to_albedo(p->coat.xyz(), swl).sample : coat_tint_.eval_albedo_spectrum(it, swl).sample);
                SP<Fresnel> fresnel_cc = make_shared<FresnelDielectric>(SampledSpectrum(swl, cc_ior), swl);
                SP<GGXMicrofacet> microfacet_cc = make_shared<GGXMicrofacet>(make_float2(cc_roughness));
                UP<MicrofacetReflection> cc_refl = make_unique<MicrofacetReflection>(cc_weight * weight * cc_tint, swl,
                                                                                     microfacet_cc);
                UP<CoatLobe> cc_lobe = make_unique<CoatLobe>(fresnel_cc, std::move(cc_refl), flag, shading_frame);
                SampledSpectrum cc_albedo = cc_lobe->albedo(cos_theta);
                WeightedLobe w_cc_lobe(cc_albedo.average(), std::move(cc_lobe));
                weight = layering_weight(cc_albedo, weight);
                if (programmed()) w_cc_lobe.weight() = cast<float>(cc_weight != 0.f);
                lobes.push_back(std::move(w_cc_lobe));
            });
        }
        if (switches_[EMetallic]) {
            outline("principled metallic", [&] {
                metallic = (spec ? Float{spec->w} : (p ? Float{p->spec.w} : metallic_.evaluate(it, swl)->as_scalar())) * front_factor;
                SP<FresnelF82Tint> fresnel_f82 = make_shared<FresnelF82Tint>(color, swl);
                fresnel_f82->init_from_F82(specular_tint);
                UP<MicrofacetReflection> metal_refl = make_unique<MicrofacetReflection>(weight * metallic,
                                                                                        swl, microfacet);
                WeightedLobe metal_lobe(metallic * weight.average(),
                                        make_unique<MetallicLobe>(fresnel_f82, std::move(metal_refl), flag, shading_frame));
                stable_lobe = select(stable_layers && metallic == 1.f && flag == SurfaceData::NearSpec,
                                     uint(lobes.size()), stable_lobe);
                if (programmed()) metal_lobe.weight() = cast<float>(metallic != 0.f);
                lobes.push_back(std::move(metal_lobe));
                weight *= (1.0f - metallic);
            });
        }
        if (switches_[ETrans]) {
            outline("principled transmission", [&] {
                Float trans_weight = transmission;
                float_array etas = it.correct_eta(iors);
                Float eta = etas[0];
                auto fresnel = make_shared<FresnelDielectric>(SampledSpectrum{swl, eta}, swl);
                SampledSpectrum t_weight = trans_weight * weight;
                SP<Fresnel> fresnel_schlick = make_shared<FresnelSchlick>(schlick_F0_from_ior(eta) * specular_tint, etas, swl);
                UP<Lobe> dielectric = make_unique<DielectricLobe>(fresnel_schlick, microfacet, color, false,
                                                                  flag, shading_frame);
                WeightedLobe trans_lobe(t_weight.average(), t_weight.average(), std::move(dielectric));
                stable_lobe = select(stable_layers && metallic == 0.f && transmission == 1.f && flag == SurfaceData::NearSpec,
                                     uint(lobes.size()), stable_lobe);
                lobes.push_back(std::move(trans_lobe));
                weight *= (1.0f - trans_weight);
            });
        }
        if (switches_[ESpec]) {
            outline("principled specular", [&] {
                Float f0 = schlick_F0_from_ior(ior);
                SP<Fresnel> fresnel_schlick = make_shared<FresnelSchlick>(f0 * specular_tint, iors, swl);
                UP<Lobe> spec_refl = make_unique<SpecularLobe>(fresnel_schlick,
                                                               make_unique<MicrofacetReflection>(weight, swl, microfacet),
                                                               flag,
                                                               shading_frame);
                SampledSpectrum spec_refl_albedo = spec_refl->albedo(cos_theta);
                WeightedLobe specular_lobe(spec_refl_albedo.average(), std::move(spec_refl));
                lobes.push_back(std::move(specular_lobe));
                weight = layering_weight(spec_refl_albedo, weight);
            });
        }
        if (switches_[EDiffuse]) {
            outline("principled diffuse", [&] {
                SampledSpectrum diff_weight = color * weight * front_factor;
                WeightedLobe diffuse_lobe{diff_weight.average(),
                                          make_shared<DiffuseLobe>(diff_weight, swl, shading_frame)};
                lobes.push_back(std::move(diffuse_lobe));
            });
        }
        UP<LobeSet> ret = make_unique<PrincipledLobeSet>(std::move(lobes), stable_lobe);
        return ret;
    }

    // GI-only construction. Keep the ordinary material path above verbatim so
    // compression cannot alter ordinary PT or ReSTIR DI shader generation.
    [[nodiscard]] UP<Lobe> create_gi_lobe_set(const Interaction &it, const SampledWavelengths &swl) const noexcept {
        uint gi_configuration = (uint(!programmed() && two_sided_) << 6u) | (uint(sheen_mode_ == SheenLTC::Approximate) << 7u);
        for (uint i = 0u; i < LobeType::Count; ++i) gi_configuration |= uint(switches_[i]) << i;
        gi_principled::begin_material(it.material_id(), gi_configuration, swl.dimension() == 3u && spectrum()->impl_type() == "srgb");
        optional<material_graph::Parameters> p;
        if (programmed() && !gi_principled::reading()) p.emplace(program_.evaluate(it.uv));
        ShadingFrame shading_frame = material_frame(it, swl, p);
        Float transmission = gi_principled::scalar(18u, [&] { return (p ? Float{p->optics.z} : transmission_weight_.evaluate(it, swl)->as_scalar()); });
        Float cos_theta = dot(it.wo, it.ng);
        Float front_factor = cast<float>(cos_theta > 0.f);
        if (programmed() || two_sided_) {
            // Two-sided reflection applies to opaque surfaces only. Keep the
            // geometric normal and transmissive interfaces unchanged so eta,
            // ray offsets and one-sided emission retain their original meaning.
            Bool opaque = transmission <= 0.f;
            if (programmed()) opaque &= (*program_.record().surface).z > .5f;
            Float side = select(opaque && dot(it.wo, shading_frame.normal()) < 0.f, -1.f, 1.f);
            shading_frame.y *= side;
            shading_frame.z *= side;
            shading_frame.dn_du *= side;
            shading_frame.dn_dv *= side;
            front_factor = select(opaque, 1.f, front_factor);
            cos_theta = select(opaque, abs(cos_theta), cos_theta);
        }
        const_cast<Interaction &>(it).shading = shading_frame;
        LobeSet::Lobes lobes;
        SampledSpectrum color = gi_principled::color(0u, [&] { return (p ? spectrum()->decode_to_albedo(p->base.xyz(), swl).sample : color_.eval_albedo_spectrum(it, swl).sample); });
        DynamicArray<float> iors = gi_principled::reading()
            ? DynamicArray<float>{1u, gi_principled::value(16u)} : (p ? DynamicArray<float>{1u, Float{p->optics.x}} : ior_.evaluate(it, swl).array);
        if (gi_principled::writing()) {
            gi_principled::row(4u).x = iors.as_scalar();
            if (iors.size() != 1u) Env::instance().get<Bool>(gi_principled::ReadyKey) = false;
        }
        Float ior = iors.as_scalar();
        Float authored_roughness = gi_principled::scalar(3u, [&] { return (p ? Float{p->base.w} : roughness_.evaluate(it, swl)->as_scalar()); });
        Float roughness = ocarina::clamp(authored_roughness, 0.0001f, 1.f);
        Float anisotropic = gi_principled::scalar(17u, [&] { return (p ? Float{p->optics.y} : anisotropic_.evaluate(it, swl)->as_scalar()); });
        SampledSpectrum specular_tint = gi_principled::color(4u, [&] { return (p ? spectrum()->decode_to_albedo(p->spec.xyz(), swl).sample : spec_tint_.eval_albedo_spectrum(it, swl).sample); });

        Float2 alpha = principled_alpha(roughness, anisotropic);

        Float alpha_min = min(alpha.x, alpha.y);
        Uint flag = gi_principled::reading()
            ? select((gi_principled::flags() & gi_principled::BaseNearBit) != 0u, SurfaceData::NearSpec, SurfaceData::Glossy)
            : select(alpha_min < alpha_threshold_, SurfaceData::NearSpec, SurfaceData::Glossy);
        if (gi_principled::writing()) gi_principled::set_flags(gi_principled::flags() |
            select(flag == SurfaceData::NearSpec, gi_principled::BaseNearBit, 0u));

        SP<GGXMicrofacet> microfacet = make_shared<GGXMicrofacet>(alpha.x, alpha.y);

        SampledSpectrum weight = SampledSpectrum::one(swl.dimension());
        Bool stable_layers = true;
        Float metallic = 0.f;
        Uint stable_lobe = InvalidUI32;
        Bool ideal_glass = false;

        if (switches_[ESheen]) {
            outline("principled sheen", [&] {
                SampledSpectrum sheen_tint = gi_principled::color(8u, [&] { return (p ? spectrum()->decode_to_albedo(p->sheen.xyz(), swl).sample : sheen_tint_.eval_albedo_spectrum(it, swl).sample); });
                Float sheen_weight = gi_principled::scalar(11u, [&] { return (p ? Float{p->sheen.w} : sheen_weight_.evaluate(it, swl)->as_scalar()); }) * front_factor;
                stable_layers &= sheen_weight == 0.f;
                Float sheen_roughness = gi_principled::scalar(20u, [&] { return (p ? Float{p->surface.x} : sheen_roughness_.evaluate(it, swl)->as_scalar()); });
                UP<SheenLTC> sheen_ltc = make_unique<SheenLTC>(sheen_mode_, cos_theta,
                                                               sheen_tint * sheen_weight * weight,
                                                               sheen_roughness, swl, shading_frame);
                SampledSpectrum sheen_albedo = sheen_ltc->albedo(cos_theta);
                WeightedLobe sheen_lobe(sheen_albedo.average(), std::move(sheen_ltc));
                if (programmed()) sheen_lobe.weight() = cast<float>(sheen_weight != 0.f);
                lobes.push_back(std::move(sheen_lobe));
                weight = layering_weight(sheen_albedo, weight);
            });
        }
        if (switches_[ECoat]) {
            outline("principled coat", [&] {
                Float cc_weight = gi_principled::scalar(15u, [&] { return (p ? Float{p->coat.w} : coat_weight_.evaluate(it, swl)->as_scalar()); }) * front_factor;
                stable_layers &= cc_weight == 0.f;
                Float cc_roughness = clamp(gi_principled::scalar(21u, [&] { return (p ? Float{p->surface.y} : coat_roughness_.evaluate(it, swl)->as_scalar()); }), 0.0001f, 1.f);
                cc_roughness = principled_coat_alpha(cc_roughness);
                Uint flag = gi_principled::reading()
                    ? select((gi_principled::flags() & gi_principled::CoatNearBit) != 0u, SurfaceData::NearSpec, SurfaceData::Glossy)
                    : select(cc_roughness < alpha_threshold_, SurfaceData::NearSpec, SurfaceData::Glossy);
                if (gi_principled::writing()) gi_principled::set_flags(gi_principled::flags() |
                    select(flag == SurfaceData::NearSpec, gi_principled::CoatNearBit, 0u));
                Float cc_ior = gi_principled::scalar(19u, [&] { return (p ? Float{p->optics.w} : coat_ior_.evaluate(it, swl)->as_scalar()); });
                SampledSpectrum cc_tint = gi_principled::color(12u, [&] { return (p ? spectrum()->decode_to_albedo(p->coat.xyz(), swl).sample : coat_tint_.eval_albedo_spectrum(it, swl).sample); });
                SP<Fresnel> fresnel_cc = make_shared<FresnelDielectric>(SampledSpectrum(swl, cc_ior), swl);
                SP<GGXMicrofacet> microfacet_cc = make_shared<GGXMicrofacet>(make_float2(cc_roughness));
                UP<MicrofacetReflection> cc_refl = make_unique<MicrofacetReflection>(cc_weight * weight * cc_tint, swl,
                                                                                     microfacet_cc);
                UP<CoatLobe> cc_lobe = make_unique<CoatLobe>(fresnel_cc, std::move(cc_refl), flag, shading_frame);
                SampledSpectrum cc_albedo = cc_lobe->albedo(cos_theta);
                WeightedLobe w_cc_lobe(cc_albedo.average(), std::move(cc_lobe));
                weight = layering_weight(cc_albedo, weight);
                if (programmed()) w_cc_lobe.weight() = cast<float>(cc_weight != 0.f);
                lobes.push_back(std::move(w_cc_lobe));
            });
        }
        if (switches_[EMetallic]) {
            outline("principled metallic", [&] {
                metallic = gi_principled::scalar(7u, [&] { return (p ? Float{p->spec.w} : metallic_.evaluate(it, swl)->as_scalar()); }) * front_factor;
                SP<FresnelF82Tint> fresnel_f82 = make_shared<FresnelF82Tint>(color, swl);
                fresnel_f82->init_from_F82(specular_tint);
                UP<MicrofacetReflection> metal_refl = make_unique<MicrofacetReflection>(weight * metallic,
                                                                                        swl, microfacet);
                // Cache the original measure: FP16 can round mixed metal or
                // nonzero layer weights into an apparently pure mirror.
                // A finite GGX highlight needs a surface receiver even for NearSpec.
                // Classify before the GGX clamp and preserve the decision across FP16 storage.
                Bool ideal_metal = gi_principled::reading()
                    ? (gi_principled::flags() & gi_principled::IdealMetalBit) != 0u
                    : stable_layers && metallic == 1.f && authored_roughness <= 0.f;
                if (gi_principled::writing()) gi_principled::set_flags(gi_principled::flags() |
                    select(ideal_metal, gi_principled::IdealMetalBit, 0u));
                WeightedLobe metal_lobe(metallic * weight.average(),
                                        make_unique<GIIdealMetallicLobe>(fresnel_f82, std::move(metal_refl),
                                                                        flag, ideal_metal, shading_frame));
                stable_lobe = select(ideal_metal,
                                     uint(lobes.size()), stable_lobe);
                if (programmed()) metal_lobe.weight() = cast<float>(metallic != 0.f);
                lobes.push_back(std::move(metal_lobe));
                weight *= (1.0f - metallic);
            });
        }
        if (switches_[ETrans]) {
            outline("principled transmission", [&] {
                Float trans_weight = transmission;
                float_array etas = it.correct_eta(iors);
                Float eta = etas[0];
                auto fresnel = make_shared<FresnelDielectric>(SampledSpectrum{swl, eta}, swl);
                SampledSpectrum t_weight = trans_weight * weight;
                SP<Fresnel> fresnel_schlick = make_shared<FresnelSchlick>(schlick_F0_from_ior(eta) * specular_tint, etas, swl);
                // Preserve the original mixed-measure classification across
                // FP16 parameter compression near the native roughness cutoff.
                ideal_glass = gi_principled::reading()
                    ? (gi_principled::flags() & gi_principled::IdealGlassBit) != 0u
                    : gi_ideal_glass_enabled(true,
                        stable_layers && metallic == 0.f && transmission == 1.f && iors.size() == 1u, roughness);
                if (gi_principled::writing()) gi_principled::set_flags(gi_principled::flags() |
                    select(ideal_glass, gi_principled::IdealGlassBit, 0u));
                UP<Lobe> dielectric = make_unique<GIIdealDielectricLobe>(fresnel_schlick, microfacet, color,
                                                                         flag, ideal_glass, shading_frame);
                WeightedLobe trans_lobe(t_weight.average(), t_weight.average(), std::move(dielectric));
                stable_lobe = select(ideal_glass,
                                     uint(lobes.size()), stable_lobe);
                lobes.push_back(std::move(trans_lobe));
                weight *= (1.0f - trans_weight);
            });
        }
        if (switches_[ESpec]) {
            outline("principled specular", [&] {
                Float f0 = schlick_F0_from_ior(ior);
                SP<Fresnel> fresnel_schlick = make_shared<FresnelSchlick>(f0 * specular_tint, iors, swl);
                UP<Lobe> spec_refl = make_unique<SpecularLobe>(fresnel_schlick,
                                                               make_unique<MicrofacetReflection>(weight, swl, microfacet),
                                                               flag,
                                                               shading_frame);
                SampledSpectrum spec_refl_albedo = spec_refl->albedo(cos_theta);
                WeightedLobe specular_lobe(spec_refl_albedo.average(), std::move(spec_refl));
                lobes.push_back(std::move(specular_lobe));
                weight = layering_weight(spec_refl_albedo, weight);
            });
        }
        if (switches_[EDiffuse]) {
            outline("principled diffuse", [&] {
                SampledSpectrum diff_weight = color * weight * front_factor;
                WeightedLobe diffuse_lobe{diff_weight.average(),
                                          make_shared<DiffuseLobe>(diff_weight, swl, shading_frame)};
                lobes.push_back(std::move(diffuse_lobe));
            });
        }
        UP<LobeSet> ret = make_unique<PrincipledLobeSet>(std::move(lobes), stable_lobe, ideal_glass);
        return ret;
    }
};

}// namespace vision

VS_MAKE_CLASS_CREATOR(vision::PrincipledBSDF)
