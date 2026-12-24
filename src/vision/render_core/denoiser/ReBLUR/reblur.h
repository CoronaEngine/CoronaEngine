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
#include "reblur_dispatch.h"
#include "reblur_params.h"
#endif

namespace vision ::inline reblur {

struct GuideParam {
    ocarina::Buffer<TriangleHit> visibility;
    ocarina::Buffer<StablePlaneData> planes;
    ocarina::Buffer<SurfaceData> surfaces;
    ocarina::Buffer<SurfaceExtend> extensions;
    ocarina::Buffer<float2> motion;
    ocarina::Buffer<float> motion_depth;
    uint has_motion_depth{};
    ocarina::ByteBuffer output;
    ocarina::Buffer<float4> diffuse, specular;
    ocarina::Buffer<Guide> prepared_guides;
    ocarina::Buffer<ReSTIRGIPrefixPlane> prepared_prefix;
    ocarina::Buffer<ReSTIRGICompactPrefix> compact_prefix;
    ocarina::Buffer<uint2> prepared_headers;
    ocarina::Buffer<float> prepared_motion_y;
    uint prepared_plane{};
    uint2 size{};
    uint layered{}, stable{}, frame{}, prepared{};
};
struct PublishParam {
    ocarina::Buffer<float4> diffuse, specular, bypass;
    ocarina::Buffer<RadType4> direct, indirect;
};
#ifdef VISION_REBLUR_EDSL
struct GuidePackParam {
    GuideParam guide;
    edsl::Dispatch pack;
};
#endif
}
VISION_GPU_PARAMS(vision::reblur, GuideParam, visibility, planes, surfaces, extensions, motion, motion_depth, has_motion_depth, output, diffuse, specular, prepared_guides, prepared_prefix, compact_prefix, prepared_headers, prepared_motion_y, prepared_plane, size, layered, stable, frame, prepared) {};
VISION_GPU_PARAMS(vision::reblur, PublishParam, diffuse, specular, bypass, direct, indirect) {};
#ifdef VISION_REBLUR_EDSL
VISION_GPU_PARAMS(vision::reblur, GuidePackParam, guide, pack) {};
#endif

namespace vision::reblur {

class ReBLUR : public Denoiser {
    SP<ReblurFilter> filter_{make_shared<ReblurFilter>()};
#ifdef VISION_REBLUR_EDSL
    SP<ReblurDispatcher> dispatcher_;
    NativeCameraParams native_camera_;
    Shader<void(GuidePackParam)> prepare_and_pack_, pack_prefix_;
    bool fuse_guides_{true};
    bool compact_guides_{true};
#endif
    Settings scene_settings_;
    DataWrap settings_override_;
    bool enabled_{};
    uint frame_{InvalidUI32};
    float fov_{};
    uint64_t camera_revision_{}, projection_revision_{};
    float4x4 current_raster_{make_float4x4(1.f)}, previous_raster_{make_float4x4(1.f)};
    Shader<void(struct GuideParam)> prepare_guides_;
    Shader<void(struct PublishParam)> publish_;
    template<typename Param, bool compact = false>
    Shader<void(Param)> compile_guides(bool prefix_only) noexcept;
public:
    ReBLUR() = default;
    explicit ReBLUR(const DenoiserDesc &desc);
    void prepare() noexcept override;
    void compile() noexcept override;
    void update_resolution(uint2 resolution) noexcept override;
    void set_enabled(bool enabled) noexcept override;
    void set_stable_planes_enabled(bool enabled) noexcept override;
    bool set_reblur_settings(const DataWrap& data) noexcept override;
    [[nodiscard]] DataWrap reblur_settings() const override;
    [[nodiscard]] bool enabled() noexcept override { return enabled_; }
    [[nodiscard]] bool has_prepared_resources() const noexcept override { return filter_->resolution().x != 0u; }
    [[nodiscard]] CommandBatch dispatch(RealTimeDenoiseInput &input) noexcept override;
    void render_sub_UI(Widgets *widgets) noexcept override;
#ifdef VISION_REBLUR_EDSL
    // Rebuild the dispatcher and its programs in the new module after a hot reload.
    VS_HOTFIX_MAKE_RESTORE(Denoiser, filter_, native_camera_, fuse_guides_, compact_guides_, scene_settings_, settings_override_, enabled_, frame_, fov_, camera_revision_, projection_revision_, current_raster_, previous_raster_)
#else
    VS_HOTFIX_MAKE_RESTORE(Denoiser, filter_, scene_settings_, settings_override_, enabled_, frame_, fov_, camera_revision_, projection_revision_, current_raster_, previous_raster_)
#endif
    [[nodiscard]] string_view impl_type() const noexcept override { return "ReBLUR"; }
    [[nodiscard]] string_view category() const noexcept override { return "denoiser"; }
    [[nodiscard]] bool requires_lobe_signals() const noexcept override { return true; }
};

}// namespace vision::inline reblur
