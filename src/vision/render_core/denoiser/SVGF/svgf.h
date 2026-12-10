#pragma once

#include "math/basic_types.h"
#include "dsl/dsl.h"
#include "base/denoiser.h"
#include "poisson.h"
#include "modulator.h"
#include "variance_estimator.h"
#include "prefilter.h"
#include "utils.h"
#include "base/using.h"

namespace vision::svgf {

struct PrepareLayerParam {
    BufferDesc<StablePlaneData> planes;
    BufferDesc<SVGFDataDual> history;
    BufferDesc<RadType4> direct, indirect, temp_direct, temp_indirect;
    BufferDesc<float4> guide_position, guide_normal;
    BufferDesc<uint4> guide_identity, guide_surface;
    BufferDesc<uint> active_tiles;
    uint width{}, height{};
};

struct ResolveParam {
    // Current guides borrow the spatial-filter scratch after edge classification.
    // Previous guides have separate storage for reprojection reads.
    BufferDesc<float4> guide_position, guide_normal, guide_depth;
    BufferDesc<uint4> guide_meta;
    BufferDesc<float4> prev_guide_position, prev_guide_normal, prev_guide_depth;
    BufferDesc<uint4> prev_guide_meta;
    BufferDesc<float4> edge_position, edge_normal;
    BufferDesc<uint4> edge_identity, edge_surface;
    BufferDesc<uint> edge_flags;
    uint edge_layer{0u};
    uint2 edge_resolution{};

    uint composed_coverage{0u};
    BufferDesc<StablePlaneData> coverage_planes;
    BufferDesc<StablePlaneHistory> prev_coverage_planes;
    BufferDesc<CoveragePlaneHistory> prev_coverage_history;
    uint compact_coverage_history{0u};
    uint use_stable_planes{0u};
    uint layered{0u};
    BufferDesc<StablePlaneData> stable_planes;
    BufferDesc<StablePlaneHistory> prev_stable_planes;
    BufferDesc<SurfaceData> stable_surfaces;
    BufferDesc<SurfaceData> prev_stable_surfaces;
    BufferDesc<RadType4> direct;
    BufferDesc<RadType4> indirect;
    BufferDesc<float4> history_direct;
    BufferDesc<float4> history_indirect;
    BufferDesc<float4> output_direct;
    BufferDesc<float4> output_indirect;
    BufferDesc<TriangleHit> visibility;
    BufferDesc<TriangleHit> prev_visibility;
    BufferDesc<float2> motion_vectors;
    array_float3 camera_pos;
    array_float3 prev_camera_pos;
    uint history_valid{0u};
    uint channel_kind{0u};
    uint frame_index{0u};
    float alpha{1.f};
    float interior_alpha{1.f};
};

}// namespace vision::svgf

OC_PARAM_STRUCT(vision::svgf, PrepareLayerParam, planes, history, direct, indirect, temp_direct, temp_indirect,
                guide_position, guide_normal, guide_identity, guide_surface, active_tiles, width, height){};

OC_PARAM_STRUCT(vision::svgf, ResolveParam, guide_position, guide_normal, guide_depth, guide_meta, prev_guide_position, prev_guide_normal, prev_guide_depth, prev_guide_meta, edge_position, edge_normal, edge_identity, edge_surface, edge_flags, edge_layer, edge_resolution, composed_coverage, coverage_planes, prev_coverage_planes, prev_coverage_history, compact_coverage_history, use_stable_planes, layered, stable_planes, prev_stable_planes, stable_surfaces, prev_stable_surfaces, direct, indirect,
                history_direct, history_indirect, output_direct, output_indirect,
                visibility, prev_visibility, motion_vectors, camera_pos, prev_camera_pos,
                history_valid, channel_kind, frame_index, alpha, interior_alpha){};

namespace vision::svgf {
class SVGF : public Denoiser, public GBufferCallback, public enable_shared_from_this<SVGF> {
public:
    // Temporal history is double-buffered to remove the read/write hazard in the
    // variance estimator: it reprojects (scatter-reads) the PREVIOUS frame's history
    // while writing the CURRENT frame's history. With a single buffer those races under
    // motion (a tap may read a neighbour slot already overwritten this frame). cur/prev
    // are selected by frame parity; each is a full buffer (offset 0), so no descriptor
    // offset semantics are relied upon.
    RegistrableBuffer<SVGFDataDual> svgf_data;
    RegistrableBuffer<SVGFDataDual> svgf_data2;

private:
    HotfixSlot<SP<PoissonFilter>> poisson_{};
    HotfixSlot<SP<Modulator>> modulator_{};
    HotfixSlot<SP<VarianceEstimator>> variance_estimator_{};
    HotfixSlot<SP<Prefilter>> prefilter_{};
    // Layer zero retains the public N-sized buffers used by diagnostics.
    std::array<Buffer<SVGFDataDual>, StablePlaneCount - 1u> layer_data_, layer_data2_;
    std::array<Buffer<float4>, StablePlaneCount> resolve_direct_, resolve_indirect_;
    std::array<Buffer<float4>, StablePlaneCount> resolve_direct2_, resolve_indirect2_;
    struct LayerState {
        float4x4 camera{};
        float fov{};
        uint frame{InvalidUI32};
        uint history{};
        uint temporal_frame{InvalidUI32};
        uint64_t geometry_revision{};
    };
    std::array<LayerState, StablePlaneCount> layer_state_{};
    Shader<void(ResolveParam)> resolve_shader_;
    Shader<void(ResolveParam)> coverage_guide_shader_, legacy_resolve_shader_;
    Shader<void(ResolveParam)> previous_coverage_guide_shader_;
    Shader<void(ResolveParam)> total_resolve_shader_, total_legacy_resolve_shader_;
    Buffer<float4> coverage_position_, coverage_normal_, coverage_depth_;
    Buffer<uint4> coverage_meta_;
    Buffer<uint> edge_flags_;
    Shader<void(ResolveParam)> edge_guide_shader_, edge_classify_shader_, spatial_edge_classify_shader_;
    Shader<void(ResolveParam)> tiled_edge_classify_shader_;
    uint edge_frame_{InvalidUI32}, edge_mask_{};
    Shader<void(ResolveParam)> publish_resolve_shader_;
    Shader<void(ResolveParam)> total_publish_resolve_shader_;
    Shader<void(PrepareLayerParam)> prepare_layer_shader_;
    Buffer<uint> active_tiles_;

    void prepare_resolve(uint pixel_num);
    void prepare_stable_resources(uint2 resolution, bool layered, bool guided);
    void compile_resolve();
    [[nodiscard]] CommandBatch resolve(RealTimeDenoiseInput &input);

private:
    struct Params {
        float sigma_rt_{4.0f};
        float sigma_normal_{128.f};
        float sigma_depth_{SVGFConfig::GeometryWeight::kPoissonDepthScaleDefault};
        bool spatial_filter_{true};
        bool switch_{true};
        bool coverage_only_{false};

        Params() = default;
        explicit Params(const DenoiserDesc &desc)
            : sigma_rt_(desc["sigma_rt"].as_float(4.0f)),
              sigma_normal_(desc["sigma_normal"].as_float(128.f)),
              sigma_depth_(desc["sigma_depth"].as_float(SVGFConfig::GeometryWeight::kPoissonDepthScaleDefault)),
              spatial_filter_(desc["spatial_filter"].as_bool(true)),
        //
        switch_(false), coverage_only_(desc["coverage_only"].as_bool(false)) {}
    };
    Params params_;

public:
    SVGF() = default;
    explicit SVGF(const DenoiserDesc &desc)
        : Denoiser(desc),
          svgf_data(pipeline()->bindless_array()),
          svgf_data2(pipeline()->bindless_array()),
          params_(desc) {}

    void initialize_(const vision::NodeDesc &node_desc) noexcept override;
    void compute_GBuffer(const vision::RayState &rs, const vision::Interaction &it) noexcept override;

    void restore(RuntimeObject *old_obj) noexcept override {
        Denoiser::restore(old_obj);
        VS_HOTFIX_MOVE_ATTRS(svgf_data, svgf_data2,
                           poisson_, modulator_, variance_estimator_, prefilter_, params_,
                           resolve_direct_, resolve_indirect_, resolve_direct2_, resolve_indirect2_,
                           resolve_shader_, publish_resolve_shader_, prepare_layer_shader_, active_tiles_, coverage_guide_shader_, legacy_resolve_shader_, previous_coverage_guide_shader_,
                           total_resolve_shader_, total_legacy_resolve_shader_, total_publish_resolve_shader_,
                           coverage_position_, coverage_normal_, coverage_depth_, coverage_meta_,
                           edge_flags_, edge_guide_shader_, edge_classify_shader_, spatial_edge_classify_shader_, tiled_edge_classify_shader_, edge_frame_, edge_mask_,
                           layer_data_, layer_data2_, layer_state_)
        if (!old_obj_) return;
        if (poisson_) poisson_->set_svgf(this);
        if (modulator_) modulator_->set_svgf(this);
        if (variance_estimator_) variance_estimator_->set_svgf(this);
        if (prefilter_) prefilter_->set_svgf(this);
        restore_callback(*old_obj_, shared_from_this());
    }
    VS_MAKE_PLUGIN_NAME_FUNC

#define VS_MAKE_MEMBER_GETTER(member, modifier)                                             \
    [[nodiscard]] const auto modifier member() const noexcept { return params_.member##_; } \
    [[nodiscard]] auto modifier member() noexcept { return params_.member##_; }

    VS_MAKE_MEMBER_GETTER(sigma_rt, )
    VS_MAKE_MEMBER_GETTER(sigma_normal, )
    VS_MAKE_MEMBER_GETTER(sigma_depth, )
    VS_MAKE_MEMBER_GETTER(spatial_filter, )

#undef VS_MAKE_MEMBER_GETTER

    [[nodiscard]] PoissonFilter *poisson() noexcept { return poisson_.get(); }
    [[nodiscard]] const PoissonFilter *poisson() const noexcept { return poisson_.get(); }

    template<typename Param>
    void bind_tiles(Param &param) const { param.active_tiles = active_tiles_.descriptor(); }

    void prepare_buffers();
    void render_sub_UI(Widgets *widgets) noexcept override;
    /// Current-frame history half (written this frame). Selected by frame parity.
    [[nodiscard]] BufferView<SVGFDataDual> svgf_buffer_cur(uint frame_index, uint layer = 0u) const noexcept {
        if (layer > 0u) return ((frame_index & 1u) == 0u) ? layer_data_[layer - 1u].view() : layer_data2_[layer - 1u].view();
        return ((frame_index & 1u) == 0u) ? svgf_data.view() : svgf_data2.view();
    }
    /// Previous-frame history half (read-only this frame).
    [[nodiscard]] BufferView<SVGFDataDual> svgf_buffer_prev(uint frame_index, uint layer = 0u) const noexcept {
        if (layer > 0u) return ((frame_index & 1u) == 0u) ? layer_data2_[layer - 1u].view() : layer_data_[layer - 1u].view();
        return ((frame_index & 1u) == 0u) ? svgf_data2.view() : svgf_data.view();
    }
    [[nodiscard]] bool history_valid(const RealTimeDenoiseInput &input) const noexcept;
    [[nodiscard]] bool needs_stable_plane_history(uint frame) const noexcept override;
    [[nodiscard]] bool uses_compact_coverage_history() const noexcept override { return params_.coverage_only_; }
    void prepare() noexcept override;
    void compile() noexcept override;
    [[nodiscard]] bool has_prepared_resources() const noexcept override {
        return svgf_data.has_registered() || resolve_direct_[0].size() != 0u;
    }
    void update_resolution(uint2 resolution) noexcept override;
    [[nodiscard]] CommandBatch dispatch(vision::RealTimeDenoiseInput &input) noexcept override;
    void set_enabled(bool enabled) noexcept override;
    void set_stable_planes_enabled(bool enabled) noexcept override;
    [[nodiscard]] bool enabled() noexcept override;
};

}// namespace vision::svgf
