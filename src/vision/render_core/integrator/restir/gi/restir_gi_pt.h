#pragma once
#include "base/scattering/material_program.h"

#include "restir_gi_prefix_storage.h"
#include "restir_gi_candidate.h"
#include "base/scattering/half_storage.h"
#include "base/scattering/material.h"
#include "base/scattering/gi_principled_parameters.h"
#include "base/mgr/scene.h"
#include "base/sensor/frame_buffer.h"

namespace vision {
// Packed RGB Principled receiver. Scalar words keep the array stride at 88 bytes.
struct ReSTIRGIPTSurface {
    array<uint, 22> words{};
};
static_assert(sizeof(ReSTIRGIPTSurface) == 88u);
struct ReSTIRGIBaseSurface {
    array<uint, 18> words{};
};
static_assert(sizeof(ReSTIRGIBaseSurface) == 72u);
// Explicit validation only, never allocated by normal rendering.
struct ReSTIRGIPTReference {
    array<float4, 13> fields{};
    uint4 identity{}, metadata{}, hit_words{};
};
static_assert(sizeof(ReSTIRGIPTReference) == 256u);
}
OC_STRUCT(vision, ReSTIRGIPTSurface, words) {};
OC_STRUCT(vision, ReSTIRGIBaseSurface, words) {};
OC_STRUCT(vision, ReSTIRGIPTReference, fields, identity, metadata, hit_words) {};

namespace vision::restir_gi {
[[nodiscard]] Uint encode_normal(const Float3 &normal) noexcept;
[[nodiscard]] Float3 decode_normal(const Uint &packed) noexcept;

// With both optional layers off, begin_material leaves their tint (10,11)
// and weight/roughness (15,16) words zero. Keep all other encodings intact.
inline constexpr array<uint, 18> BaseSurfaceWords{
    0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 12u, 13u, 14u, 17u, 18u, 19u, 20u, 21u};

[[nodiscard]] inline ReSTIRGIBaseSurfaceVar compact_surface(const ReSTIRGIPTSurfaceVar &p) noexcept {
    ReSTIRGIBaseSurfaceVar result;
    for (uint i = 0u; i < BaseSurfaceWords.size(); ++i) result.words[i] = p.words[BaseSurfaceWords[i]];
    return result;
}
[[nodiscard]] inline ReSTIRGIPTSurfaceVar expand_surface(const ReSTIRGIBaseSurfaceVar &p) noexcept {
    ReSTIRGIPTSurfaceVar result;
    for (uint i : {10u, 11u, 15u, 16u}) result.words[i] = 0u;
    for (uint i = 0u; i < BaseSurfaceWords.size(); ++i) result.words[BaseSurfaceWords[i]] = p.words[i];
    return result;
}

[[nodiscard]] inline Float2 standard_oct(const Float3 &normal) noexcept {
    Float3 n = normal / (abs(normal.x) + abs(normal.y) + abs(normal.z));
    Float2 wrapped = (1.f - abs(n.yx())) * select(n.xy().decay() >= make_float2(0.f), Float2{make_float2(1.f)}, Float2{make_float2(-1.f)});
    return select(n.z >= 0.f, n.xy(), wrapped) * .5f + .5f;
}
[[nodiscard]] inline Float3 standard_unoct(const Float2 &encoded) noexcept {
    Float2 f = encoded * 2.f - 1.f;
    Float3 n = make_float3(f, 1.f - abs(f.x) - abs(f.y));
    Float t = saturate(-n.z);
    n.x += select(n.x >= 0.f, -t, t);
    n.y += select(n.y >= 0.f, -t, t);
    return normalize(n);
}
[[nodiscard]] inline Uint standard_r11(const Float3 &rgb) noexcept {
    Uint r = f32tof16(rgb.x), g = f32tof16(rgb.y), b = f32tof16(rgb.z);
    return ((r << 17u) & 0xffe00000u) | ((g << 6u) & 0x001ffc00u) | ((b >> 5u) & 0x000003ffu);
}
[[nodiscard]] inline Float3 standard_unr11(const Uint &rgb) noexcept {
    Uint r = (rgb >> 17u) & 0x7ff0u, g = (rgb >> 6u) & 0x7ff0u, b = (rgb << 5u) & 0x7fe0u;
    Float2 rg = unpack_storage_half2(r | (g << 16u));
    return make_float3(rg, unpack_storage_half2(b).x);
}

struct PTEval { Float3 diffuse{make_float3(0.f)}, specular{make_float3(0.f)}; };
struct PTSurfaceView {
    Interaction it{false};
    TriangleHitVar hit;
    Float3 normal{make_float3(0.f, 0.f, 1.f)};
    Float3 diffuse_guide{make_float3(0.f)}, specular_guide{make_float3(0.f)};
    Float2 roughness{make_float2(1.f)};
    Float depth{0.f};
    Uint plane_hash{0u};
    Bool valid{false};
    std::array<Float4, 6> parameters{make_float4(0.f), make_float4(0.f), make_float4(0.f),
                                   make_float4(0.f), make_float4(0.f), make_float4(0.f)};

    [[nodiscard]] Bool transmission_receiver() const noexcept {
        return pt_transmissive(parameters[4].z, parameters[0].w);
    }
    [[nodiscard]] Bool transmission_path() const noexcept {
        return transmission_receiver() || prefix_has_transmission(plane_hash);
    }

    void load_parameters() const noexcept {
        for (uint i = 0u; i < 6u; ++i) gi_principled::row(i) = parameters[i];
    }
    template<typename F>
    void with_evaluator(const SampledWavelengths &swl, F &&evaluate) const noexcept {
        gi_principled::CompilationScope decode{true};
        load_parameters();
        Toolkit::scene().materials().dispatch(it.material_id(), [&](const Material *material) {
            auto bsdf = material->create_evaluator(it, swl);
            evaluate(bsdf);
        });
    }

    [[nodiscard]] Float3 f(const Float3 &wi, const SampledWavelengths &swl,
                           const MaterialEvaluator *evaluator = nullptr) const noexcept {
        auto response = [&](const MaterialEvaluator &bsdf) {
            return Toolkit::spectrum()->linear_srgb(bsdf.evaluate(it.wo, wi, MaterialEvalMode::F).f, swl);
        };
        if (evaluator) return response(*evaluator);
        Float3 result = make_float3(0.f);
        with_evaluator(swl, [&](const MaterialEvaluator &bsdf) { result = response(bsdf); });
        return result;
    }
    // Final MIS evaluates a roughened copy of the complete receiver. The
    // original parameters and true transport evaluation remain unchanged.
    [[nodiscard]] Float3 f_roughness_clamp(const Float &minimum_roughness, const Float3 &wi,
                                          const SampledWavelengths &swl) const noexcept {
        PTSurfaceView rough = *this;
        rough.parameters[0].w = max(rough.parameters[0].w, minimum_roughness);
        rough.parameters[5].w = as<float>(as<uint>(rough.parameters[5].w) &
            ~(gi_principled::BaseNearBit | gi_principled::IdealGlassBit | gi_principled::IdealMetalBit));
        return rough.f(wi, swl);
    }
    [[nodiscard]] PTEval evaluate(const Float3 &wi, const SampledWavelengths &swl) const noexcept {
        PTEval result;
        with_evaluator(swl, [&](const MaterialEvaluator &bsdf) {
            Float3 total = f(wi, swl, &bsdf);
            Float3 fraction = bsdf.specular_fraction_rgb(it.wo, wi);
            result.specular = total * fraction;
            result.diffuse = total - result.specular;
        });
        return result;
    }
};

[[nodiscard]] inline ReSTIRGIPTSurfaceVar pack_pt_surface(const PTSurfaceView &s) noexcept {
    auto pack_pair = [](const Float2 &v) { return f32tof16(v.x) | (f32tof16(v.y) << 16u); };
    ReSTIRGIPTSurfaceVar p;
    $if(s.valid) {
        const Float4 position_depth = make_float4(s.it.pos, s.depth);
        for (uint i = 0u; i < 4u; ++i) p.words[i] = as<uint>(Float{position_depth[i]});
        // Re-evaluation uses the original draw's PDF. Preserve the angular
        // precision of narrow glossy lobes with the reservoir's SNORM16 codec.
        p.words[4] = encode_normal(s.it.ng);
        p.words[5] = encode_normal(s.it.shading.z);
        p.words[6] = encode_normal(s.it.shading.x);
        p.words[7] = s.it.material_id();
        for (uint i = 0u; i < 4u; ++i) p.words[8u + i] = standard_r11(s.parameters[i].xyz());
        p.words[12] = pack_pair(make_float2(s.parameters[0].w, s.parameters[1].w));
        p.words[13] = pack_pair(s.parameters[4].xy());
        p.words[14] = pack_pair(s.parameters[4].zw());
        p.words[15] = pack_pair(make_float2(s.parameters[2].w, s.parameters[5].x));
        p.words[16] = pack_pair(make_float2(s.parameters[3].w, s.parameters[5].y));
        p.words[17] = standard_r11(s.diffuse_guide);
        p.words[18] = standard_r11(s.specular_guide);
        // Material similarity only uses roughness.y. BSDF roughness is in word 12.
        p.words[19] = encode_normal(s.it.wo);
        p.words[20] = as<uint>(s.roughness.y);
        // Bits 0..18 hold material flags, 19..27 the branch (at most five vertices),
        // 28..29 the plane, and 30..31 the nonzero and sign bits of handedness.
        const Float hand = sign(dot(cross(s.it.shading.z, s.it.shading.x), s.it.shading.y));
        const Uint hash = s.plane_hash;
        p.words[21] = as<uint>(s.parameters[5].w) | gi_principled::ValidBit |
                      ((hash & 0x1ffu) << 19u) | ((hash & 0x03000000u) << 4u) |
                      select(hand != 0.f, 0x40000000u, 0u) | (as<uint>(hand) & 0x80000000u);
    };
    return p;
}
[[nodiscard]] inline PTSurfaceView unpack_pt_surface(const ReSTIRGIPTSurfaceVar &p) noexcept {
    PTSurfaceView s;
    s.it.pos = make_float3(as<float>(p.words[0]), as<float>(p.words[1]), as<float>(p.words[2]));
    s.depth = as<float>(p.words[3]);
    s.it.ng = decode_normal(p.words[4]);
    s.it.shading.z = decode_normal(p.words[5]);
    s.it.shading.x = decode_normal(p.words[6]);
    s.it.set_material(p.words[7]);
    const Uint data = p.words[21];
    const Float hand = as<float>((data & 0x80000000u) | select((data & 0x40000000u) != 0u, 0x3f800000u, 0u));
    s.it.shading.y = normalize(cross(s.it.shading.z, s.it.shading.x)) * hand;
    s.normal = s.it.shading.z;
    s.plane_hash = ((data >> 19u) & 0x1ffu) | ((data >> 4u) & 0x03000000u);
    s.valid = (data & gi_principled::ValidBit) != 0u;
    Float2 rm = unpack_storage_half2(p.words[12]);
    Float2 sw = unpack_storage_half2(p.words[15]), cw = unpack_storage_half2(p.words[16]);
    s.parameters[0] = make_float4(standard_unr11(p.words[8]), rm.x);
    s.parameters[1] = make_float4(standard_unr11(p.words[9]), rm.y);
    s.parameters[2] = make_float4(standard_unr11(p.words[10]), sw.x);
    s.parameters[3] = make_float4(standard_unr11(p.words[11]), cw.x);
    s.parameters[4] = make_float4(unpack_storage_half2(p.words[13]), unpack_storage_half2(p.words[14]));
    s.parameters[5] = make_float4(sw.y, cw.y, 0.f, as<float>(data & 0x7ffffu));
    s.diffuse_guide = standard_unr11(p.words[17]);
    s.specular_guide = standard_unr11(p.words[18]);
    s.it.wo = decode_normal(p.words[19]);
    s.roughness = make_float2(0.f, as<float>(p.words[20]));
    return s;
}

[[nodiscard]] inline ReSTIRGIPTReferenceVar pack_pt_reference(const PTSurfaceView &s) noexcept {
    ReSTIRGIPTReferenceVar p;
    p.fields[0] = make_float4(s.it.pos, s.it.prim_area);
    p.fields[1] = make_float4(s.it.wo, s.depth);
    p.fields[2] = make_float4(s.it.time, s.roughness.x);
    p.fields[3] = make_float4(s.it.ng, s.roughness.y);
    p.fields[4] = make_float4(s.it.ng_local, 0.f);
    p.fields[5] = make_float4(s.it.shading.x, s.it.uv.x);
    p.fields[6] = make_float4(s.it.shading.y, s.it.uv.y);
    p.fields[7] = make_float4(s.it.shading.z, s.it.du_dx);
    p.fields[8] = make_float4(s.it.shading.dn_du, s.it.du_dy);
    p.fields[9] = make_float4(s.it.shading.dn_dv, s.it.dv_dx);
    p.fields[10] = make_float4(s.diffuse_guide, s.it.dv_dy);
    p.fields[11] = make_float4(s.specular_guide, 0.f);
    p.fields[12] = make_float4(s.normal, 0.f);
    p.identity = make_uint4(s.it.material_id(), s.it.light_id(), s.it.inst_id, s.it.prim_id);
    p.metadata = make_uint4(cast<uint>(s.valid), s.plane_hash, 0u, 0u);
    p.hit_words = make_uint4(s.hit.inst_id, s.hit.prim_id, as<uint2>(Float2{s.hit.bary}));
    return p;
}

[[nodiscard]] inline PTSurfaceView unpack_pt_reference(const ReSTIRGIPTReferenceVar &p) noexcept {
    PTSurfaceView s;
    s.it.pos = p.fields[0].xyz(); s.it.prim_area = p.fields[0].w;
    s.it.wo = p.fields[1].xyz(); s.depth = p.fields[1].w;
    s.it.time = p.fields[2].xyz(); s.roughness.x = p.fields[2].w;
    s.it.ng = p.fields[3].xyz(); s.roughness.y = p.fields[3].w;
    s.it.ng_local = p.fields[4].xyz();
    s.it.shading.x = p.fields[5].xyz(); s.it.uv.x = p.fields[5].w;
    s.it.shading.y = p.fields[6].xyz(); s.it.uv.y = p.fields[6].w;
    s.it.shading.z = p.fields[7].xyz(); s.it.du_dx = p.fields[7].w;
    s.it.shading.dn_du = p.fields[8].xyz(); s.it.du_dy = p.fields[8].w;
    s.it.shading.dn_dv = p.fields[9].xyz(); s.it.dv_dx = p.fields[9].w;
    s.diffuse_guide = p.fields[10].xyz(); s.it.dv_dy = p.fields[10].w;
    s.specular_guide = p.fields[11].xyz(); s.normal = p.fields[12].xyz();
    s.it.set_material(p.identity.x); s.it.set_light(p.identity.y);
    s.it.inst_id = p.identity.z; s.it.prim_id = p.identity.w;
    s.valid = p.metadata.x != 0u; s.plane_hash = p.metadata.y;
    s.hit.inst_id = p.hit_words.x; s.hit.prim_id = p.hit_words.y;
    s.hit.bary = as<float2>(Uint2{p.hit_words.zw()});
    return s;
}

struct SharedMaterialInputs {
    bool base{}, specular{};
};

// Evaluated at shader construction for both the producer and the consumer.
// Loading a constant locally costs less than moving it through a screen buffer.
[[nodiscard]] inline SharedMaterialInputs shared_material_inputs(const Material *material) noexcept {
    if (material_program(material)) return {};
    if (material->impl_type() != "principled_bsdf") return {};
    const auto graph = [&](const char *name) {
        const auto *slot = material->input_slot(name);
        if (!slot || !slot->valid()) return false;
        const auto type = slot->node()->impl_type();
        return type != "number" && type != "constant";
    };
    return {graph("color") || graph("roughness"), graph("spec_tint") || graph("metallic")};
}

[[nodiscard]] Float4 build_pt_prefix(const PrefixStorage &storage, ReSTIRGI &env, const Uint &di_active,
                                     const Var<GBufferParam> &gbuffer, const Var<ReSTIRGICameraParam> *motion_camera,
                                     ReSTIRGIPrefixAuxVar &aux, bool reuse_camera_hit) noexcept;
}
