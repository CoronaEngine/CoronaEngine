//
// Created by ling.zhu on 2025/8/6.
//

#pragma once

#include "math/basic_types.h"
#include "dsl/dsl.h"
#include "base/denoiser.h"
#include "params.h"
#include "filter.h"
#include "render_core/integrator/restir/gi/restir_gi_prefix_storage.h"
#ifdef VISION_REBLUR_EDSL
#include "edsl_nrd.h"
#include "edsl_nrd_params.h"
#endif

namespace vision ::inline reblur {

struct GuideParam {
    BufferDesc<TriangleHit> visibility;
    BufferDesc<StablePlaneData> planes;
    BufferDesc<SurfaceData> surfaces;
    BufferDesc<SurfaceExtend> extensions;
    BufferDesc<float2> motion;
    BufferDesc<float> motion_depth;
    uint has_motion_depth{};
    BufferDesc<> output;
    BufferDesc<float4> diffuse, specular;
    BufferDesc<Guide> prepared_guides;
    BufferDesc<ReSTIRGIPrefixPlane> prepared_prefix;
    BufferDesc<uint4> prepared_headers;
    BufferDesc<float> prepared_motion_y;
    uint prepared_plane{};
    uint2 size{};
    uint layered{}, stable{}, frame{}, prepared{};
};
struct PublishParam {
    BufferDesc<float4> diffuse, specular, bypass;
    BufferDesc<RadType4> direct, indirect;
};
#ifdef VISION_REBLUR_EDSL
struct GuidePackParam {
    GuideParam guide;
    edsl::Dispatch pack;
};
#endif
}
OC_PARAM_STRUCT(vision::reblur, GuideParam, visibility, planes, surfaces, extensions, motion, motion_depth, has_motion_depth, output, diffuse, specular, prepared_guides, prepared_prefix, prepared_headers, prepared_motion_y, prepared_plane, size, layered, stable, frame, prepared) {};
OC_PARAM_STRUCT(vision::reblur, PublishParam, diffuse, specular, bypass, direct, indirect) {};
#ifdef VISION_REBLUR_EDSL
OC_PARAM_STRUCT(vision::reblur, GuidePackParam, guide, pack) {};
#endif

namespace vision::reblur {

class ReBLUR : public Denoiser {
    SP<ReblurFilter> filter_{make_shared<ReblurFilter>()};
#ifdef VISION_REBLUR_EDSL
    SP<EdslReblur> edsl_;
    NativeCameraParams native_camera_;
    Shader<void(GuidePackParam)> prepare_and_pack_, pack_prefix_;
    bool fuse_guides_{true};
    bool compact_guides_{true};
#endif
    Settings scene_settings_;
    DataWrap settings_override_;
    SP<Denoiser> coverage_;
    bool enabled_{};
    uint frame_{InvalidUI32};
    float fov_{};
    uint64_t camera_revision_{}, projection_revision_{};
    float4x4 current_raster_{make_float4x4(1.f)}, previous_raster_{make_float4x4(1.f)};
    Shader<void(struct GuideParam)> prepare_guides_;
    Shader<void(struct PublishParam)> publish_;
    [[nodiscard]] bool coverage_enabled() const noexcept;
public:
    ReBLUR() = default;
    explicit ReBLUR(const DenoiserDesc &desc);
    void initialize_(const NodeDesc &desc) noexcept override;
    void prepare() noexcept override;
    void compile() noexcept override;
    void update_resolution(uint2 resolution) noexcept override;
    void set_enabled(bool enabled) noexcept override;
    void set_stable_planes_enabled(bool enabled) noexcept override;
    bool set_reblur_settings(const DataWrap& data) noexcept override;
    [[nodiscard]] DataWrap reblur_settings() const override;
    [[nodiscard]] bool enabled() noexcept override { return enabled_; }
    [[nodiscard]] bool needs_stable_plane_history(uint frame) const noexcept override {
        return coverage_enabled() && (!coverage_ || coverage_->needs_stable_plane_history(frame));
    }
    [[nodiscard]] bool uses_compact_coverage_history() const noexcept override {
        return coverage_enabled() && coverage_ && coverage_->uses_compact_coverage_history();
    }
    [[nodiscard]] bool has_prepared_resources() const noexcept override { return filter_->resolution().x != 0u; }
    [[nodiscard]] CommandBatch dispatch(RealTimeDenoiseInput &input) noexcept override;
    void render_sub_UI(Widgets *widgets) noexcept override;
#ifdef VISION_REBLUR_EDSL
    VS_HOTFIX_MAKE_RESTORE(Denoiser, filter_, edsl_, native_camera_, prepare_and_pack_, pack_prefix_, fuse_guides_, compact_guides_, scene_settings_, settings_override_, coverage_, enabled_, frame_, fov_, camera_revision_, projection_revision_, current_raster_, previous_raster_, prepare_guides_, publish_)
#else
    VS_HOTFIX_MAKE_RESTORE(Denoiser, filter_, scene_settings_, settings_override_, coverage_, enabled_, frame_, fov_, camera_revision_, projection_revision_, current_raster_, previous_raster_, prepare_guides_, publish_)
#endif
    [[nodiscard]] string_view impl_type() const noexcept override { return "ReBLUR"; }
    [[nodiscard]] string_view category() const noexcept override { return "denoiser"; }
    [[nodiscard]] bool requires_lobe_signals() const noexcept override { return true; }
};

}// namespace vision::inline reblur
