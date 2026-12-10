//
// Created by Zero on 2023/5/30.
//

#pragma once

#include "dsl/dsl.h"
#include "node.h"
#include "window/GUI/widgets.h"
#include "sensor/frame_buffer.h"
#include "sensor/light_field_types.h"
#include "base/using.h"
#include <cstdlib>

namespace vision {

// ReSTIR+REBLUR uses centred primary rays without an extra coverage
// filter. The old coverage-AA path remains a diagnostic comparison.
[[nodiscard]] inline bool denoiser_coverage_aa_enabled(string_view integrator, string_view denoiser) noexcept {
    if (integrator != "rt" || denoiser != "ReBLUR") return true;
    const char *value = std::getenv("VISION_RESTIR_EXTRA_AA");
    return value && value[0] == '1';
}

struct DenoiseLobeInput {
    // Linear RGB with world-space hit distance in w; zero distance is unsampled.
    BufferView<float4> diffuse_radiance_hitdist, specular_radiance_hitdist;
    BufferView<float4> output_diffuse, output_specular;
};

struct RealTimeDenoiseInput {
    /// Semantics of the two radiance channels (direct/indirect buffers). The denoiser
    /// (e.g. SVGF modulator) demodulates differently per kind, so the producer MUST set
    /// this. PathTracingIntegrator splits diffuse/specular; RealTimeIntegrator (ReSTIR)
    /// produces direct/indirect lighting. Mislabeling demodulates by the wrong albedo.
    enum class ChannelKind : uint {
        DiffuseSpecular = 0,///< direct = diffuse, indirect = specular
        DirectIndirect = 1  ///< direct = direct lighting, indirect = indirect lighting
    };

    uint2 resolution{};
    uint frame_index{};

    bool has_lobe_signals{false};
    DenoiseLobeInput lobe_signals;
    // ReSTIR deterministic stable radiance receives its direct-light factor.
    float stable_radiance_factor{1.f};
    // Explicit final-output-only contract: filtered lobe buffers need not be
    // published when dispatch composes their complete signal into rt_buffer.
    // Submit all layers in ascending order; raw lobe storage may be retired.
    bool compose_only{false};
    // Dispatch result: the final lobe pass wrote the complete FP32 rt_buffer.
    bool composed_lobe_output{};
    // Optional AOS reblur::Guide records supplied by a private transport
    // producer. REBLUR converts them through its usual SOA/NRD pack path.
    BufferView<std::byte> prepared_reblur_guides;
    // Immutable ReSTIR GI terminals decoded into a register Guide by REBLUR.
    BufferView<std::byte> prepared_reblur_prefix;
    BufferView<uint4> prepared_reblur_headers;
    BufferView<float> prepared_reblur_motion_y;
    // Independent DI/GI histories are composed explicitly by their owner.
    bool allow_fused_composition{true};

//    BufferView<float4> output;
//    BufferView<float4> radiance;

    BufferView<RadType4> direct;
    BufferView<RadType4> indirect;

    BufferView<float2> motion_vec;
    // Optional primary-surface viewZ(previous point) - viewZ(current point).
    BufferView<float> motion_depth;

    /// Primary geometry source - other geometry data computed from this
    BufferView<TriangleHit> visibility;
    BufferView<TriangleHit> prev_visibility;

    // Optional single-plane reflection guides. Primary visibility remains intact.
    bool use_stable_planes{false};
    BufferView<SurfaceData> stable_surfaces;
    BufferView<SurfaceData> prev_stable_surfaces;
    BufferView<SurfaceExtend> surface_extensions;

    // Bounded layer views already include their storage offset.
    uint layer_index{0u};
    uint layer_count{1u};
    BufferView<StablePlaneData> stable_planes;
    BufferView<StablePlaneHistory> prev_stable_planes;

    // Complete DirectIndirect pixel signal, after layer illumination filtering.
    // Coverage includes deterministic emission/sky and all complementary paths.
    bool composed_coverage{false};
    // Lobe composition has placed the complete pixel signal in direct and
    // zero in indirect. Coverage may omit the unused indirect history/channel.
    bool total_radiance_coverage{false};
    BufferView<StablePlaneData> coverage_planes;
    BufferView<StablePlaneHistory> prev_coverage_planes;
    BufferView<CoveragePlaneHistory> prev_coverage_history;

    /// Camera positions for depth calculation from visibility buffer
    array_float3 camera_pos{};
    array_float3 prev_camera_pos{};

    ChannelKind channel_kind{ChannelKind::DiffuseSpecular};
};

/// Light field specific denoising input (extends RealTimeDenoiseInput)
/// Used by SSAT denoiser for 5D phase-space reconstruction
struct LightFieldDenoiseInput : RealTimeDenoiseInput {
    // Light field parameters (use common types from light_field_types.h)
    LenticularParams lenticular{};
    LightFieldGeometry geometry{};
    
    // Transforms
    float4x4 l2w{make_float4x4(1.f)};
    float4x4 prev_l2w{make_float4x4(1.f)};
    
    /// Get subpixel resolution (width*3, height)
    [[nodiscard]] uint2 subpixel_resolution() const noexcept {
        return make_uint2(static_cast<uint>(lenticular.res_w) * 3u,
                          static_cast<uint>(lenticular.res_h));
    }
    
    /// Get total subpixels
    [[nodiscard]] uint total_subpixels() const noexcept {
        return static_cast<uint>(lenticular.res_w) * static_cast<uint>(lenticular.res_h) * 3u;
    }
    
    /// Get z_ref (focal distance = ZPP depth)
    [[nodiscard]] float z_ref() const noexcept { return geometry.d_f; }
};

class Denoiser : public Node, public GUIRenderable {
public:
    using Desc = DenoiserDesc;

public:
    Denoiser() = default;
    explicit Denoiser(const DenoiserDesc &desc)
        : Node(desc) {}

    virtual void compile() noexcept {}

    [[nodiscard]] virtual bool requires_lobe_signals() const noexcept { return false; }

    // Keep history storage available; callers may omit an unused frame's copy.
    [[nodiscard]] virtual bool needs_stable_plane_history(uint frame) const noexcept { return true; }
    [[nodiscard]] virtual bool uses_compact_coverage_history() const noexcept { return false; }

    /// Cached resources still need resize/scene recompilation while disabled.
    [[nodiscard]] virtual bool has_prepared_resources() const noexcept { return false; }

    bool render_UI(Widgets *widgets) noexcept override {
        return widgets->use_folding_header(ocarina::format("{} denoiser", impl_type().data()), [&] {
            render_sub_UI(widgets);
        });
    }

    /// for real time denoise
    virtual CommandBatch dispatch(RealTimeDenoiseInput &input) noexcept {
        return {};
    }
    
    /// For light field denoising (SSAT)
    /// Override in subclasses that support light field displays
    /// @return true if this denoiser supports light field input
    [[nodiscard]] virtual bool supports_lightfield() const noexcept { return false; }
    
    /// Dispatch light field denoising
    /// Default implementation falls back to standard dispatch
    virtual CommandBatch dispatch_lightfield(LightFieldDenoiseInput &input) noexcept {
        return dispatch(input);
    }

    /// Runtime override hook for headless evaluation and experiments.
    virtual void set_enabled(bool enabled) noexcept {}
    virtual void set_stable_planes_enabled(bool enabled) noexcept {}
    // Camera-local REBLUR overrides; other denoisers leave them untouched.
    virtual bool set_reblur_settings(const DataWrap& data) noexcept { return false; }
    [[nodiscard]] virtual DataWrap reblur_settings() const { return DataWrap::object(); }
    virtual bool set_relax_settings(const DataWrap& data) noexcept { return false; }
    [[nodiscard]] virtual DataWrap relax_settings() const { return DataWrap::object(); }
    
    [[nodiscard]] virtual bool enabled() noexcept {
        return false;
    }
    
    /// @brief Update internal buffers when resolution changes
    virtual void update_resolution(uint2 resolution) noexcept {}
};

}// namespace vision
