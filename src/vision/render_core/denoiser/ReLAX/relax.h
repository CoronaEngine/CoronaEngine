//
// Created by ling.zhu on 2025/8/6.
//

#pragma once

#include "math/basic_types.h"
#include "dsl/dsl.h"
#include "base/denoiser.h"
#include "filter.h"
#include "render_core/integrator/restir/gi/restir_gi_prefix_storage.h"

namespace vision::relax {

struct GuideParam {
    Buffer<TriangleHit> visibility;
    Buffer<StablePlaneData> planes;
    Buffer<SurfaceData> surfaces;
    Buffer<SurfaceExtend> extensions;
    Buffer<float2> motion;
    Buffer<float4> output;
    Buffer<float4> diffuse, specular;
    Buffer<float4> packed_diffuse, packed_specular;
    uint layered{}, stable{}, frame{};
};
struct PrefixParam {
    Buffer<ReSTIRGIPrefixPlane> planes;
    Buffer<uint2> headers;
    Buffer<float> motion_y;
    Buffer<float4> output, diffuse, specular, packed_diffuse, packed_specular;
    Buffer<uint2> noisy_d, noisy_s;
    Buffer<uint> factors; // Half pairs D.rg, D.b/S.r, S.gb and motion.xy in four dense columns.
    Buffer<float4> geometry;
    Texture2D spatial;
    uint plane{};
};
struct PublishParam {
    Buffer<float4> diffuse, specular, bypass;
    Buffer<RadType4> direct, indirect;
};
}
VISION_GPU_PARAMS(vision::relax, GuideParam, visibility, planes, surfaces, extensions, motion, output, diffuse, specular, packed_diffuse, packed_specular, layered, stable, frame) {};
VISION_GPU_PARAMS(vision::relax, PrefixParam, planes, headers, motion_y, output, diffuse, specular, packed_diffuse, packed_specular, noisy_d, noisy_s, factors, geometry, spatial, plane) {};
VISION_GPU_PARAMS(vision::relax, PublishParam, diffuse, specular, bypass, direct, indirect) {};

namespace vision::relax {

class ReLAX : public Denoiser {
    SP<Filter> filter_{make_shared<Filter>()};
    Settings scene_settings_;
    DataWrap settings_override_;
    bool enabled_{};
    bool compiled_{};
    uint frame_{InvalidUI32}, resolved_frame_{InvalidUI32};
    float fov_{};
    uint64_t camera_revision_{}, projection_revision_{};
    float4x4 current_raster_{make_float4x4(1.f)}, previous_raster_{make_float4x4(1.f)};
    float4x4 current_view_{make_float4x4(1.f)}, previous_view_{make_float4x4(1.f)};
    Shader<void(GuideParam)> prepare_guides_;
    Shader<void(PrefixParam)> prepare_prefix_, prepare_compact_prefix_;
    Shader<void(struct PublishParam)> publish_;
    Shader<void(Buffer<float4>, Buffer<float4>, uint, uint, float)> resolve_edges_;
    Shader<void(Buffer<float4>, Texture2D, uint, uint, float)> resolve_texture_;
    Shader<void(GuideParam)> compile_guides();
    Shader<void(PrefixParam)> compile_prefix(bool compact);
public:
    ReLAX() = default;
    explicit ReLAX(const DenoiserDesc &desc);
    void prepare() noexcept override;
    void compile() noexcept override;
    void update_resolution(uint2 resolution) noexcept override;
    void set_enabled(bool enabled) noexcept override;
    void set_stable_planes_enabled(bool enabled) noexcept override;
    bool set_relax_settings(const DataWrap& data) noexcept override;
    [[nodiscard]] DataWrap relax_settings() const override;
    [[nodiscard]] bool enabled() noexcept override { return enabled_; }
    [[nodiscard]] bool has_prepared_resources() const noexcept override { return filter_->resolution().x != 0u; }
    [[nodiscard]] CommandBatch dispatch(RealTimeDenoiseInput &input) noexcept override;
    [[nodiscard]] string_view impl_type() const noexcept override { return "ReLAX"; }
    [[nodiscard]] string_view category() const noexcept override { return "denoiser"; }
    [[nodiscard]] bool requires_lobe_signals() const noexcept override { return true; }
};

}// namespace vision::relax
