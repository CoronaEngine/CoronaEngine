//
// Created by Zero on 03/10/2022.
//

#pragma once

#include "math/basic_types.h"
#include "dsl/dsl.h"
#include "math/geometry.h"
#include "base/scattering/sample.h"
#include "math/optics.h"
#include "base/using.h"
#include "half_storage.h"
#include "base/integral/path_work_diagnostic.h"
#include "medium_transport.h"
#include <functional>

namespace vision {
struct SurfaceData {
public:
    static constexpr uint Miss = BxDFFlag::Unset;
    static constexpr uint NearSpec = BxDFFlag::NearSpec;
    static constexpr uint Glossy = BxDFFlag::Glossy;
    static constexpr uint Diffuse = BxDFFlag::Diffuse;

public:
    TriangleHit hit{};
    float4 normal_depth{};
    float4 pos_diff{};
    // Body color (diffuse/transmission), specular reflectivity and two roughness axes.
    float4 diffuse_roughness{};
    float4 specular_roughness{};
    // A single deterministic reflection branch. Zero is the primary surface;
    // InvalidUI32 keeps unsupported replacement paths out of stable reuse.
    // Three FP32 scalars avoid float3's 16-byte size in dense current/history records.
    array_float3 virtual_position{};
    array_float3 virtual_normal{};
    array_float3 virtual_geometric_normal{};
    array_float3 denoiser_albedo{};
    array_float3 depth_position{};
    uint approximate{false};
    uint stable_branch{0u};
    uint is_replaced{false};
    uint is_split{false};
    uint flag{Miss};
};
}// namespace vision
// clang-format off
OC_STRUCT(vision, SurfaceData, hit, normal_depth, pos_diff, diffuse_roughness, specular_roughness, virtual_position, virtual_normal, virtual_geometric_normal, denoiser_albedo, depth_position, approximate, stable_branch, is_replaced, is_split, flag) {
    void set_normal(const Float3 &n) {
        normal_depth = make_float4(n, normal_depth.w);
    }
    [[nodiscard]] Float3 normal() const noexcept { return normal_depth.xyz();}
    void set_depth(const Float &t) { normal_depth.w = t; }
    void set_position(const Float3 &p) noexcept { pos_diff.xyz() = p; }
    void set_diffuse_factor(const Float &value) noexcept { return pos_diff.w = value; }
    [[nodiscard]] Float diffuse_factor() const noexcept { return pos_diff.w;}
    [[nodiscard]] Float3 position() const noexcept { return pos_diff.xyz(); }
    [[nodiscard]] Bool near_specular() const noexcept { return flag == vision::SurfaceData::NearSpec; }
    [[nodiscard]] Float depth() const noexcept { return normal_depth.w; }
};
// clang-format on

namespace vision {
struct SurfaceExtend {
    array_float3 throughput{1.f, 1.f, 1.f};
    array_float3 view_pos{};
    float t_max{};
    array_float3 final_direction{};
    uint prefix_depth{};
};
static_assert(sizeof(SurfaceExtend) == 44u);
}// namespace vision
// clang-format off
OC_STRUCT(vision, SurfaceExtend, throughput, view_pos, t_max, final_direction, prefix_depth) {};
// clang-format om

namespace vision {
inline constexpr uint StablePlaneCount = 3u;
// Only immutable geometry/identity is needed when reprojecting the next frame.
// Keep full precision; transport state and material evaluation stay current-only.
struct StablePlaneHistorySurface {
    TriangleHit hit{};
    array_float3 virtual_position{};
    array_float3 virtual_geometric_normal{};
    uint approximate{};
    uint stable_branch{};
};
struct StablePlaneHistory {
    StablePlaneHistorySurface surface{};
    float2 motion{};
    array_float3 depth_position{};
    uint branch_sequence{1u};
    uint instance_hash{};
    uint depth{};
    uint material_id{InvalidUI32};
    uint valid{};
};
// Composed coverage reads only plane zero and whether any branch makes that
// guide ambiguous. Keep its hit and geometry at their original precision.
struct CoveragePlaneHistory {
    TriangleHit hit{};
    array_float3 virtual_position{};
    array_float3 virtual_geometric_normal{};
    array_float3 depth_position{};
    float2 motion{};
    uint stable_branch{};
    uint valid{};
    uint ambiguous{};
};
static_assert(sizeof(CoveragePlaneHistory) == 80u);
static_assert(alignof(CoveragePlaneHistory) == 16u);
static_assert(sizeof(StablePlaneHistory) <= 128u);
struct StablePlaneData {
    SurfaceData surface{};
    SurfaceExtend extension{};
    uint motion_storage{};
    array_float3 depth_position{};
    uint branch_sequence{1u};
    uint instance_hash{};
    uint depth{};
    uint material_id{InvalidUI32};
    uint flags{};

    [[nodiscard]] float2 motion() const noexcept { return unpack_storage_half2_host(motion_storage); }
    void set_motion(float2 value) noexcept { motion_storage = pack_storage_half2_host(value); }
    [[nodiscard]] uint valid() const noexcept { return flags & 1u; }
    [[nodiscard]] uint reservoir_eligible() const noexcept { return (flags >> 1u) & 1u; }
    void set_valid(uint value) noexcept { flags = (flags & ~1u) | uint(value != 0u); }
    void set_reservoir_eligible(uint value) noexcept { flags = (flags & ~2u) | (uint(value != 0u) << 1u); }
};
static_assert(sizeof(SurfaceData) == 160u);
static_assert(sizeof(StablePlaneData) == 240u);
static_assert(sizeof(StablePlaneHistory) == 96u);
}// namespace vision
OC_STRUCT(vision, StablePlaneHistorySurface, hit, virtual_position, virtual_geometric_normal,
          approximate, stable_branch) {};
OC_STRUCT(vision, StablePlaneHistory, surface, motion, depth_position,
          branch_sequence, instance_hash, depth, material_id, valid) {};
OC_STRUCT(vision, CoveragePlaneHistory, hit, virtual_position, virtual_geometric_normal,
          depth_position, motion, stable_branch, valid, ambiguous) {};
OC_STRUCT(vision, StablePlaneData, surface, extension, motion_storage, depth_position,
          branch_sequence, instance_hash, depth, material_id, flags) {
    [[nodiscard]] Float2 motion() const noexcept { return vision::unpack_storage_half2(motion_storage); }
    void set_motion(const Float2 &value) noexcept { motion_storage = vision::pack_storage_half2(value); }
    [[nodiscard]] Uint valid() const noexcept { return flags & 1u; }
    [[nodiscard]] Uint reservoir_eligible() const noexcept { return (flags >> 1u) & 1u; }
    void set_valid(const Uint &value) noexcept { flags = (flags & ~1u) | ocarina::select(value != 0u, 1u, 0u); }
    void set_reservoir_eligible(const Uint &value) noexcept { flags = (flags & ~2u) | ocarina::select(value != 0u, 2u, 0u); }
    [[nodiscard]] Var<vision::StablePlaneHistory> history() const noexcept {
        Var<vision::StablePlaneHistory> ret;
        ret.surface.hit = surface.hit;
        ret.surface.virtual_position = surface.virtual_position;
        ret.surface.virtual_geometric_normal = surface.virtual_geometric_normal;
        ret.surface.approximate = surface.approximate;
        ret.surface.stable_branch = surface.stable_branch;
        ret.motion = motion(); ret.depth_position = depth_position;
        ret.branch_sequence = branch_sequence; ret.instance_hash = instance_hash;
        ret.depth = depth; ret.material_id = material_id; ret.valid = valid();
        return ret;
    }
    [[nodiscard]] Var<vision::CoveragePlaneHistory> coverage_history(const Uint &secondary_valid) const noexcept {
        Var<vision::CoveragePlaneHistory> ret;
        ret.hit = surface.hit;
        ret.virtual_position = surface.virtual_position;
        ret.virtual_geometric_normal = surface.virtual_geometric_normal;
        ret.depth_position = depth_position;
        ret.motion = motion(); ret.stable_branch = surface.stable_branch;
        ret.valid = valid();
        ret.ambiguous = ocarina::select(secondary_valid != 0u || (valid() != 0u &&
            (surface.approximate != 0u || surface.hit->is_miss() || surface.hit.inst_id == InvalidUI32)), 1u, 0u);
        return ret;
    }
};

namespace vision {
struct HitBSDF {
public:
    array_float3 wi{};
    array_float3 bsdf{};
    float pdf{-1};
};
}// namespace vision

// clang-format off
OC_STRUCT(vision,HitBSDF, wi, bsdf, pdf) {
    [[nodiscard]] Float3 throughput() const noexcept {
        return bsdf.as_vec3() / pdf;
    }
    [[nodiscard]] Float3 safe_throughput() const noexcept {
        return ocarina::zero_if_nan_inf(throughput());
    }
    [[nodiscard]] Bool valid() const noexcept {
        return pdf > 0.f;
    }
};
// clang-format on

namespace vision {

template<typename T>
requires is_vector3_expr_v<T>
struct PartialDerivative : Frame<T, false> {
public:
    using vec_ty = T;
    using Super = Frame<T, false>;

public:
    vec_ty dn_du;
    vec_ty dn_dv;

public:
    void set_frame(const Frame<T> &frame) {
        this->x = frame.x;
        this->y = frame.y;
        this->z = frame.z;
    }
    void update(const vec_ty &norm) noexcept {
        auto is_right = Super::is_right_hand();
        this->z = norm;
        vec_ty new_x = normalize(cross(this->y, norm)) * length(this->x);
        this->x = ocarina::select(is_right, new_x, -new_x);
        vec_ty new_y = normalize(cross(norm, this->x)) * length(this->y);
        this->y = ocarina::select(is_right, new_y, -new_y);
    }
    [[nodiscard]] vec_ty dp_du() const noexcept { return this->x; }
    [[nodiscard]] vec_ty dp_dv() const noexcept { return this->y; }
    [[nodiscard]] vec_ty normal() const noexcept { return this->z; }
    [[nodiscard]] boolean_t<T> valid() const noexcept { return nonzero(normal()); }
};

using ShadingFrame = PartialDerivative<Float3>;

struct MediumInterface {
public:
    Uint inside{InvalidUI32};
    Uint outside{InvalidUI32};
    Bool declared{false};

public:
    MediumInterface() = default;
    MediumInterface(Uint in, Uint out) : inside(in), outside(out), declared(true) {}
    explicit MediumInterface(Uint medium_id) : inside(medium_id), outside(medium_id), declared(true) {}
    [[nodiscard]] Bool is_transition() const noexcept { return inside != outside; }
    [[nodiscard]] Bool has_inside() const noexcept { return inside != InvalidUI32; }
    [[nodiscard]] Bool has_outside() const noexcept { return outside != InvalidUI32; }
};

template<EPort p = EPort::D>
[[nodiscard]] Float phase_HG(const oc_float<p> &cos_theta, const oc_float<p> &g) {
    oc_float<p> denom = 1 + sqr(g) + 2 * g * cos_theta;
    return Inv4Pi * (1 - sqr(g)) / (denom * sqrt(denom));
}

class Sampler;

class PhaseFunction {
protected:
    const SampledWavelengths *swl_{};

public:
    virtual void init(Float g, const SampledWavelengths &swl) noexcept = 0;
    [[nodiscard]] virtual Bool valid() const noexcept = 0;

    [[nodiscard]] virtual ScatterEval evaluate(const Float3 &wo, const Float3 &wi, MaterialEvalMode mode,
                                               const Uint &, TransportMode) const noexcept {
        Float val = f(wo, wi);
        return {{swl_->dimension(), val}, val, 0};
    }
    [[nodiscard]] virtual PhaseSample sample(const Float3 &wo, TSampler &sampler) const noexcept = 0;
    [[nodiscard]] virtual Float f(const Float3 &wo, const Float3 &wi) const noexcept = 0;
};

class HenyeyGreenstein : public PhaseFunction {
private:
    static constexpr float InvalidG = 10;
    Float g_{InvalidG};

public:
    HenyeyGreenstein() = default;
    void init(Float g, const SampledWavelengths &swl) noexcept override {
        g_ = g;
        swl_ = &swl;
    }
    [[nodiscard]] Float f(const Float3 &wo, const Float3 &wi) const noexcept override;
    [[nodiscard]] PhaseSample sample(const Float3 &wo, TSampler &sampler) const noexcept override;
    [[nodiscard]] Bool valid() const noexcept override { return InvalidG != g_; }
};

template<typename Pos, typename Normal, typename W>
inline auto offset_ray_origin(Pos &&p_in, Normal n_in, W w) noexcept {
    n_in = ocarina::select(ocarina::dot(w, n_in) > 0, n_in, -n_in);
    return offset_ray_origin(OC_FORWARD(p_in), n_in);
}

struct Interaction {
private:
    static float s_ray_offset_factor;

public:
    [[nodiscard]] static float ray_offset_factor() noexcept;
    static void set_ray_offset_factor(float value) noexcept;
    template<typename Pos, typename Normal>
    static auto custom_offset_ray_origin(Pos &&p_in, Normal &&n_in) noexcept {
        float factor = ray_offset_factor();
        return offset_ray_origin(OC_FORWARD(p_in), OC_FORWARD(n_in) * factor);
    }

    template<typename Pos, typename Normal, typename W>
    static auto custom_offset_ray_origin(Pos &&p_in, Normal &&n_in, W w) noexcept {
        float factor = ray_offset_factor();
        return offset_ray_origin(OC_FORWARD(p_in), OC_FORWARD(n_in) * factor, w);
    }

public:
    Float3 pos;
    Float3 wo;
    Float3 time;
    Float3 ng;
    Float3 ng_local;

    Float2 uv;
    PartialDerivative<Float3> shading;
    Float prim_area{0.f};
    Uint prim_id{InvalidUI32};
    Uint inst_id{InvalidUI32};
    Float du_dx;
    Float du_dy;
    Float dv_dx;
    Float dv_dy;

private:
    Uint mat_id_{InvalidUI32};
    Uint light_id_{InvalidUI32};

private:
    // todo optimize volpt and pt
    optional<MediumInterface> mi_{};
    optional<HenyeyGreenstein> phase_{};
    optional<Uint> incident_medium_{};
    optional<Float> incident_ior_{};

public:
    explicit Interaction(bool has_medium);
    Interaction(Float3 pos, const Float3 &wo, bool has_medium);
    void init_volumetric_param(bool has_medium) noexcept;
    void init_phase(Float g, const SampledWavelengths &swl);
    [[nodiscard]] Bool has_phase();
    [[nodiscard]] float_array correct_eta(const float_array &ior) const noexcept;
    [[nodiscard]] Float correct_eta(const Float &ior) const noexcept;
    void update_wo(const Float3 &view_pos) noexcept { wo = normalize(view_pos - pos); }
    void set_medium(const Uint &inside, const Uint &outside, const Bool &declared = true);
    void set_incident_state(const RayState &state) noexcept;
    void set_material(const Uint &mat) noexcept { mat_id_ = mat; }
    void set_light(const Uint &light) noexcept { light_id_ = light; }
    [[nodiscard]] Float3 local_wo() const noexcept;
    [[nodiscard]] HenyeyGreenstein phase() const noexcept { return *phase_; }
    [[nodiscard]] MediumInterface mi() const noexcept { return *mi_; }
    [[nodiscard]] Bool has_emission() const noexcept { return light_id_ != InvalidUI32; }
    [[nodiscard]] Bool has_material() const noexcept { return mat_id_ != InvalidUI32; }
    [[nodiscard]] Uint material_inst_id() const noexcept;
    [[nodiscard]] Uint material_type_id() const noexcept;
    [[nodiscard]] Uint material_id() const noexcept { return mat_id_; }
    [[nodiscard]] Uint light_inst_id() const noexcept;
    [[nodiscard]] Uint light_type_id() const noexcept;
    OC_MAKE_MEMBER_GETTER(light_id, )
    [[nodiscard]] Bool valid() const noexcept { return prim_id != InvalidUI32; }
    [[nodiscard]] RayVar spawn_ray(const Float3 &dir) const noexcept;
    [[nodiscard]] RayVar spawn_ray(const Float3 &dir, const Float &t) const noexcept;
    [[nodiscard]] RayState spawn_ray_state(const Float3 &dir) const noexcept;
    [[nodiscard]] RayState spawn_ray_state_to(const Float3 &p) const noexcept;
    [[nodiscard]] RayVar spawn_ray_to(const Float3 &p) const noexcept;
    [[nodiscard]] Float3 robust_position() const noexcept;
    [[nodiscard]] Float3 robust_position(const Float3 &w) const noexcept;
};

#define VS_HALF_RADIANCE 0

#if VS_HALF_RADIANCE

using RadType = half;
using RadTypeVar = Var<RadType>;

using RadType4 = Vector<RadType, 4>;
using RadType4Var = Var<RadType4>;

using RadType3 = Vector<RadType, 3>;
using RadType3Var = Var<RadType3>;

template<typename... Args>
auto make_RadType4(Args &&...args) noexcept {
    return make_half4(std::forward<Args>(args)...);
}

template<typename... Args>
auto make_RadType3(Args &&...args) noexcept {
    return make_half3(std::forward<Args>(args)...);
}

#else
using RadType = float;
using RadTypeVar = Var<RadType>;

using RadType4 = Vector<RadType, 4>;
using RadType4Var = Var<RadType4>;

using RadType3 = Vector<RadType, 3>;
using RadType3Var = Var<RadType3>;

template<typename... Args>
auto make_RadType4(Args &&...args) noexcept {
    return make_float4(std::forward<Args>(args)...);
}

template<typename... Args>
auto make_RadType3(Args &&...args) noexcept {
    return make_float3(std::forward<Args>(args)...);
}

#endif

class MaterialEvaluator;
struct LightEvalContext;
// Shader construction only. The sampler still chooses the emitter, triangle and barycentrics.
using AreaLightPoint = std::function<LightEvalContext(const Uint &, const Uint &, const Float2 &)>;

// Optional observers of the ordinary PT path. They never sample a new ray or
// change its NEE/BSDF/RR decisions. The independent suffix beta preserves RGB
// channels which the source receiver's BSDF may have multiplied by zero.
struct PTPathCapture {
    // Host-only cost diagnostics. Defaults generate the production expressions.
    bool record_radiance{true};
    bool record_hit_distance{true};
    bool reuse_signal_distance{false};
    bool evaluate_signal_direct_fraction{true};
    bool native_signal_miss{true};
    // The caller starts Li with the exact ray stored alongside the frame's visibility hit.
    bool reuse_camera_hit{false};
    // GI-only reflection DI ownership; ordinary PT never enables this policy.
    bool reflection_only_direct{false};
    const Uint *shared_plane_di{};
    const AreaLightPoint *area_point{};
    Bool first_reflection_covered_by_di{true}, first_scatter_transmission{false};
    Bool active{false};
    Uint receiver_bounce{InvalidUI32};
    Float3 beta{make_float3(1.f)}, radiance{make_float3(0.f)};
    Float3 camera_specular_fraction{make_float3(0.f)};
    // Native GI signals have their own stable-plane base, independent of
    // candidate validity and the ordinary camera denoiser's first lobe.
    Uint signal_bounce{0u};
    Bool signal_base_diffuse{false}, signal_delta_only{true};
    Float signal_hit_distance{0.f};
    std::function<void(const Float3 &, const Float3 &, const Float &, const Float &,
                       const Uint &, bool)> on_signal;
    std::function<void(const Interaction &, const TriangleHitVar &, const MaterialEvaluator &,
                       const Uint &, const SampledSpectrum &)> on_surface;
    std::function<void(const Interaction &, const TriangleHitVar &, const MaterialEvaluator &,
                       const BSDFSample &, const Uint &, const SampledSpectrum &)> on_sample;
    std::function<void(const Interaction &)> on_endpoint;
    // Already weighted camera-path emitter/miss contributions. Empty observers
    // generate no extra expressions in ordinary PT or ReSTIR DI shaders.
    std::function<void(const TriangleHitVar &, const Float3 &, const Uint &,
                       const Float3 &, const Float3 &)> on_emission;
};

struct HitContext {
public:
    Uint2 *medium_events{};
    // Host-only opt-in capture pointer. nullptr generates no diagnostic shader AST.
    path_cost::PathWorkCountersVar *work_counters{};
    PTPathCapture *path_capture{};
    mutable TriangleHitVar *hit{};
    mutable Interaction *it{};
    mutable RadType3Var *Ld{};
    // Specular-channel accumulator for diffuse/specular denoiser split (PT path).
    // When non-null, Li() routes glossy/specular radiance here; the diffuse channel is
    // derived as total - specular. Other callers leave it null -> split() == false ->
    // the split code is host-gated out (zero behavior change).
    mutable RadType3Var *Ld_specular{};
    mutable Float3 *direct_specular{};
    mutable Float3 *bypass{};
    mutable Float2 *lobe_hitdist{};
    // ReSTIR GI starts at the secondary vertex; DI already owns emission
    // reached by that first continuation ray. Later emission remains indirect.
    bool suppress_initial_emission{false};
    const Bool *suppress_initial_emission_if{};
    bool complete_terminal_direct{false};
    // Roulette counts all surface scatters, including a caller-owned prefix.
    const Uint *rr_depth_offset{};
    // A caller may tune roulette without weighting the returned radiance.
    const Float *rr_survival_scale{};
    Float3 *captured_secondary_normal{};
    // ReSTIR's direct channel also owns emission reached by its first BSDF ray.
    bool restir_direct_split{false};
    // ReSTIR can opt into distinct finite and infinite shadow connections. Ordinary PT
    // keeps its original light sampling and Geometry::occluded expressions.
    bool restir_shadow_connections{false};

public:
    HitContext() = default;
    HitContext(Interaction &it)
        : it(&it) {}
    HitContext(TriangleHitVar &hit)
        : hit(&hit) {}
    HitContext(RadType3Var &Ld) : Ld(&Ld) {}
    HitContext(RadType3Var &Ld, RadType3Var &Ld_specular) : Ld(&Ld), Ld_specular(&Ld_specular) {}
    HitContext(TriangleHitVar &hit, Interaction &it) {
        this->hit = &hit;
        this->it = &it;
    }
    [[nodiscard]] bool split() const noexcept { return Ld_specular != nullptr; }
};

template<typename T>
[[nodiscard]] ray_t<T> spawn_ray(T pos, T normal, T dir) {
    normal *= select(dot(normal, dir) > 0, 1.f, -1.f);
    T org = offset_ray_origin(pos, normal);
    return make_ray(org, dir);
}

template<typename T, typename U>
[[nodiscard]] ray_t<T> spawn_ray(T pos, T normal, T dir, U t_max) {
    normal *= select(dot(normal, dir) > 0, 1.f, -1.f);
    T org = offset_ray_origin(pos, normal);
    return make_ray(org, dir, t_max);
}

template<typename T>
[[nodiscard]] ray_t<T> spawn_ray_to(T p_start, T n_start, T p_target) {
    T dir = p_target - p_start;
    n_start *= select(dot(n_start, dir) > 0, 1.f, -1.f);
    T org = offset_ray_origin(p_start, n_start);
    dir = p_target - org;
    return make_ray(org, dir, 1 - ShadowEpsilon);
}

template<typename T>
[[nodiscard]] ray_t<T> spawn_ray_to(T p_start, T n_start, T p_target, T n_target) {
    T dir = p_target - p_start;
    n_target *= select(dot(n_target, -dir) > 0, 1.f, -1.f);
    p_target = offset_ray_origin(p_target, n_target);
    n_start *= select(dot(n_start, dir) > 0, 1.f, -1.f);
    T org = offset_ray_origin(p_start, n_start);
    dir = p_target - org;
    return make_ray(org, dir, 1 - ShadowEpsilon);
}

struct SpacePoint {
    Float3 pos;
    Float3 ng;
    SpacePoint() = default;
    explicit SpacePoint(Float3 p) : pos(std::move(p)) {}
    SpacePoint(Float3 p, Float3 n)
        : pos(std::move(p)), ng(std::move(n)) {}
    explicit SpacePoint(const Interaction &it)
        : pos(it.pos), ng(it.ng) {}

    [[nodiscard]] Float3 robust_pos(const Float3 &dir) const noexcept {
        Float factor = select(dot(ng, dir) > 0, 1.f, -1.f);
        return Interaction::custom_offset_ray_origin(pos, ng * factor);
    }

    [[nodiscard]] RayVar spawn_ray(const Float3 &dir) const noexcept {
        return vision::spawn_ray(pos, ng, dir);
    }
    [[nodiscard]] RayVar spawn_ray_to(const Float3 &p) const noexcept {
        return vision::spawn_ray_to(pos, ng, p);
    }
    [[nodiscard]] RayVar spawn_ray_to(const SpacePoint &lsc) const noexcept {
        return vision::spawn_ray_to(pos, ng, lsc.pos, lsc.ng);
    }
};

struct GeometrySurfacePoint : public SpacePoint {
    Float2 uv{};
    GeometrySurfacePoint() = default;
    using SpacePoint::SpacePoint;
    explicit GeometrySurfacePoint(const Interaction &it, Float2 uv)
        : SpacePoint(it), uv(uv) {}
    GeometrySurfacePoint(Float3 p, Float3 ng, Float2 uv)
        : SpacePoint{p, ng}, uv(uv) {}
};

/**
 * A point on light
 * used to eval light PDF or lighting to LightSampleContext
 */
struct LightEvalContext : public GeometrySurfacePoint {
    Float PDF_pos{};
    using GeometrySurfacePoint::GeometrySurfacePoint;
    LightEvalContext() = default;
    LightEvalContext(const GeometrySurfacePoint &gsp, Float PDF_pos)
        : GeometrySurfacePoint(gsp), PDF_pos(std::move(PDF_pos)) {}
    LightEvalContext(Float3 p, Float3 ng, Float2 uv, Float PDF_pos)
        : GeometrySurfacePoint{std::move(p), std::move(ng), std::move(uv)},
          PDF_pos(std::move(PDF_pos)) {}
    LightEvalContext(const Interaction &it)
        : GeometrySurfacePoint{it, it.uv}, PDF_pos(1.f / it.prim_area) {}
};

struct LightSampleContext : public SpacePoint {
    Float3 ns;
    const AreaLightPoint *area_point{};
    LightSampleContext() = default;
    LightSampleContext(const Interaction &it)
        : SpacePoint(it), ns(it.shading.normal()) {}
    LightSampleContext(Float3 p, Float3 ng, Float3 ns)
        : SpacePoint{std::move(p), std::move(ng)},
          ns(std::move(ns)) {}
};

struct AttrEvalContext {
public:
    enum Tag : uint {
        UV = 1 << 0,
        Position = 1 << 1,
        Ng = 1 << 2,
        LocalNg = 1 << 3,
        Ns = 1 < 4,
        Tangent = 1 << 5,
        Wo = 1 << 6,
        All = UV | Position | Ng | LocalNg | Ns | Tangent | Wo,
    };

    using OPFloat3 = optional<Float3>;

public:
    Tag tag{UV};
    float_array array{1u};

private:
    OPFloat3 pos_;
    OPFloat3 ng_;
    OPFloat3 ng_local_;
    OPFloat3 ns_;
    OPFloat3 tangent_;
    OPFloat3 wo_;

public:
    AttrEvalContext() = default;
    AttrEvalContext(const float_array &array) : array(array) {}
    AttrEvalContext(const Interaction &it) : array(20u) {
        init(it);
    }
    AttrEvalContext(const Float2 &uv)
        : array(float_array::from_vec(uv)) {}
    void init(const Interaction &it) noexcept;
    [[nodiscard]] const float_array *operator->() const noexcept { return &array; }
    [[nodiscard]] float_array *operator->() noexcept { return &array; }
    [[nodiscard]] Float2 uv() const noexcept;
    [[nodiscard]] Float3 uvw() const noexcept;
    [[nodiscard]] Float3 pos() const noexcept;
    [[nodiscard]] Float3 ng() const noexcept;
    [[nodiscard]] Float3 ng_local() const noexcept;
    [[nodiscard]] Float3 ns() const noexcept;
    [[nodiscard]] Float3 tangent() const noexcept;
    [[nodiscard]] Float3 wo() const noexcept;
};

}// namespace vision
