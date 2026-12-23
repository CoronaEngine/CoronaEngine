//
// Created by Zero on 10/09/2022.
//

#pragma once

#include "base/node.h"
#include "base/encoded_object.h"
#include "gpu_runtime/runtime.h"
#include "base/scattering/interaction.h"
#include "base/denoiser.h"
#include "base/illumination/lightsampler.h"
#include "base/scattering/material.h"
#include "base/sampler.h"
#include "math/warp.h"
#include "base/using.h"
#include <string_view>

namespace vision {

class Pipeline;

class Sampler;

class RenderEnv;

struct IntegratorStageProfile {
    struct Pass {
        std::string name, context;
        uint32_t width{}, height{};
        double ms{};
    };
    std::vector<Pass> passes;
    bool enabled{false};
    double gbuffer_ms{0.0};
    double sampling_mask_ms{0.0};
    double path_tracing_ms{0.0};
    double stable_build_ms{0.0};
    double stable_fill_ms{0.0};
    double restir_di_ms{0.0};
    double restir_gi_ms{0.0};
    double spatial_angular_ms{0.0};
    double temporal_ms{0.0};
    double combine_ms{0.0};
    double postprocess_ms{0.0};
    double render_final_ms{0.0};
};

//"integrator": {
//    "type": "pt",
//    "param": {
//        "min_depth": 5,
//        "max_depth": 16,
//        "rr_threshold": 1
//    }
//}
class Integrator : public Node, public GUIRenderable, public EncodedObject {
public:
    using Desc = IntegratorDesc;
    using signature = void(uint);

protected:
    struct GpuTiming;
    mutable SP<GpuTiming> gpu_timing_;
    mutable double denoise_ms_{};
    mutable uint frame_index_{};
    mutable double render_time_{};
    mutable double cur_render_time_{};
    mutable IntegratorStageProfile cur_stage_profile_{};
    ocarina::Shader<signature> shader_;

    using Stage = double IntegratorStageProfile::*;
    void reset_gpu_timing() const noexcept;
    void submit_passes(ocarina::Stream &stream, ocarina::CommandBatch commands, Stage stage,
                       std::string_view context) const;
    auto stage_submitter(ocarina::Stream &stream) const {
        return [this, &stream](ocarina::CommandBatch commands, Stage stage, std::string_view context = {}) {
            if (cur_stage_profile_.enabled) submit_passes(stream, std::move(commands), stage, context);
            else stream << std::move(commands);
        };
    }
    void begin_denoise_timing(ocarina::Stream &stream) const noexcept;
    void end_denoise_timing(ocarina::Stream &stream) const noexcept;

public:
    Integrator() = default;
    explicit Integrator(const IntegratorDesc &desc)
        : Node(desc) {}
    void restore(RuntimeObject *old_obj) noexcept override {
        Node::restore(old_obj);
        VS_HOTFIX_MOVE_ATTRS(frame_index_, render_time_, cur_render_time_, cur_stage_profile_, gpu_timing_, denoise_ms_, shader_, datas_)
        if (old_obj_) restore_owner(*old_obj_);
    }
    virtual void compile() noexcept = 0;
    virtual Float3 Li(RayState rs, Float scatter_pdf, const HitContext &hc, const RenderEnv &render_env) const noexcept {
        return Li(rs, scatter_pdf, spectrum()->one(), hc, render_env);
    }
    virtual Float3 Li(RayState rs, Float scatter_pdf, SampledSpectrum throughput,
                      const HitContext &hc, const RenderEnv &render_env) const noexcept = 0;
    virtual Float3 Li(RayState rs, Float scatter_pdf, const Uint &max_depth, SampledSpectrum throughput,
                      bool only_direct, const HitContext &hc, const RenderEnv &render_env) const noexcept {
        OC_ERROR_FORMAT("{} Li error", typeid(*this).name());
        return make_float3(0.f);
    }
    [[nodiscard]] virtual bool has_denoiser() const noexcept { return false; }
    // Subpixel film samples need accumulation or reconstruction before display.
    [[nodiscard]] virtual bool jitter_primary_samples() const noexcept { return true; }
    [[nodiscard]] virtual bool participating_media_enabled() const noexcept { return false; }
    [[nodiscard]] virtual bool medium_diagnostics_enabled() const noexcept { return false; }
    virtual void set_denoise_enabled(bool enabled) noexcept {}
    // Optional ReSTIR capability; other integrators ignore the camera preference.
    virtual void set_stable_planes_enabled(bool enabled) noexcept {}
    [[nodiscard]] virtual bool stable_planes_enabled() const noexcept { return false; }
    virtual bool set_settings(const DataWrap &overrides) noexcept { return false; }
    [[nodiscard]] virtual DataWrap settings() const { return DataWrap::object(); }
    void upload_immediately() noexcept override {
        EncodedObject::upload_immediately();
    }
    virtual void update_resolution(uint2 res) noexcept {}
    OC_MAKE_MEMBER_GETTER(frame_index, )
    OC_MAKE_MEMBER_GETTER(render_time, )
    void submit_display_pass(ocarina::Stream &stream, ocarina::CommandBatch commands) const;
    // Device time, available after the frame's existing completion wait.
    void resolve_gpu_timing() const noexcept;
    [[nodiscard]] double cur_denoise_time() const noexcept;
    OC_MAKE_MEMBER_GETTER(cur_render_time, )
    OC_MAKE_MEMBER_GETTER(cur_stage_profile, &)
    void increase_frame_index() const noexcept { frame_index_++; }
    void reset_frame_index() const noexcept { frame_index_ = 0; }
    void accumulate_render_time(double ms) const noexcept {
        cur_render_time_ = ms;
        render_time_ += ms;
    }
    void update_device_data() noexcept override {}
    virtual void invalidation() const noexcept;
    // Checked by the viewport before rendering so unsupported ReSTIR settings can use PT.
    [[nodiscard]] virtual const char *render_incompatibility() const noexcept { return nullptr; }
    [[nodiscard]] virtual bool allows_path_tracing_fallback() const noexcept { return false; }
    virtual void render() const noexcept {}
};

using TIntegrator = TObject<Integrator>;

struct RenderEnv {
private:
    mutable optional<Uint> frame_index_{};
    mutable optional<SampledWavelengths> swl_{};

public:
    void reset() noexcept {
        frame_index_.reset();
        swl_.reset();
    }
    void emplace_frame_index(const Uint &val) const noexcept {
        frame_index_.emplace(val);
    }
    void emplace_sampled_wavelengths(const SampledWavelengths &val) const noexcept {
        swl_.emplace(val);
    }
    [[nodiscard]] Uint &frame_index() const noexcept { return *frame_index_; }
    [[nodiscard]] SampledWavelengths &sampled_wavelengths() const noexcept { return *swl_; }
    void initial(TSampler &sampler, const Uint &frame_index, const TSpectrum &spectrum) noexcept;
};
}// namespace vision

namespace vision {
struct PTParam {
    uint frame_index{};
    uint dimension_index{1u};
    uint enable_sparse_sampling{0u};
    Buffer<RayData> rays{};
    Buffer<float4> colors{};
    Buffer<RadType4> indirect{};
    Buffer<RadType4> direct{};
    Buffer<uint> sampling_mask{};
};
}// namespace vision

VISION_GPU_PARAMS(vision, PTParam, frame_index, dimension_index, enable_sparse_sampling, rays, colors, indirect, direct, sampling_mask){};

namespace vision {

enum MISMode {
    EBoth = 0,
    ELight,
    EBSDF
};

class IlluminationIntegrator : public Integrator {
protected:
    EncodedData<uint> max_depth_{};
    EncodedData<uint> min_depth_{};
    EncodedData<float> rr_threshold_{};
    MISMode mis_mode_{};
    SP<ScreenBuffer> albedo_{make_shared<ScreenBuffer>("IlluminationIntegrator::albedo_")};
    SP<ScreenBuffer> emission_{make_shared<ScreenBuffer>("IlluminationIntegrator::emission_")};

    /// Material computation is separated from access memory
    bool separate_{false};
    HotfixSlot<SP<Denoiser>> denoiser_{};
    ocarina::Shader<void(PTParam)> path_tracing_;
    ocarina::GpuBuffer<path_cost::PathWorkCounters> path_work_counters_;
    struct MediumDiagnosticTotals {
        uint64_t boundary_crossings{};
        uint64_t scattering_events{};
        uint64_t sampled_frames{};
    };
    bool medium_diagnostics_compiled_{false};
    ocarina::GpuBuffer<uint> medium_diagnostic_counters_;
    mutable SP<MediumDiagnosticTotals> medium_diagnostics_totals_{make_shared<MediumDiagnosticTotals>()};

    [[nodiscard]] DataWrap illumination_settings() const;
    [[nodiscard]] static bool merge_illumination_setting(DataWrap &candidate, const std::string &key,
                                                         const DataWrap &value) noexcept;
    void apply_illumination_settings(const DataWrap &candidate) noexcept;

public:
    IlluminationIntegrator() = default;
    explicit IlluminationIntegrator(const IntegratorDesc &desc);
    VS_HOTFIX_MAKE_RESTORE(Integrator, max_depth_, min_depth_, rr_threshold_, mis_mode_,
                           albedo_, emission_, separate_, denoiser_)
    OC_ENCODABLE_FUNC(Integrator, max_depth_, min_depth_, rr_threshold_)
    VS_MAKE_GUI_STATUS_FUNC(Integrator, denoiser_)
    OC_MAKE_MEMBER_GETTER(separate, )
    [[nodiscard]] uint suffix_depth() const noexcept { return max_depth_.hv(); }
    [[nodiscard]] Uint runtime_suffix_depth() const noexcept { return *max_depth_; }
    [[nodiscard]] Uint runtime_min_depth() const noexcept { return *min_depth_; }
    [[nodiscard]] Denoiser *denoiser() noexcept { return denoiser_.get(); }
    [[nodiscard]] const Denoiser *denoiser() const noexcept { return denoiser_.get(); }
    // Read-only effective settings for integrators with private denoisers.
    [[nodiscard]] virtual DataWrap reblur_context_settings() const { return DataWrap::object(); }
    void invalidation() const noexcept override {
        Integrator::invalidation();
        medium_diagnostics_totals_ = make_shared<MediumDiagnosticTotals>();
    }
    bool render_UI(Widgets *widgets) noexcept override;
    void set_denoise_enabled(bool enabled) noexcept override {
        if (denoiser_) {
            denoiser_->set_enabled(enabled);
        }
    }
    [[nodiscard]] bool has_denoiser() const noexcept override { return bool(denoiser_); }
    [[nodiscard]] Float correct_bsdf_weight(Float weight, Uint bounce) const noexcept {
        switch (mis_mode_) {
            case MISMode::EBSDF: {
                weight = 1.f;
                break;
            }
            case MISMode::ELight: {
                weight = ocarina::select(bounce == 0, weight, 0.f);
                break;
            }
            default: break;
        }
        return weight;
    };

    void compile_path_tracing(bool lobe_signals = true) noexcept;
    [[nodiscard]] CommandBatch path_tracing(const PTParam &param, uint2 res) const noexcept;
    template<typename SF, typename SS>
    [[nodiscard]] SampledSpectrum direct_light_mis(const Interaction &it, const SF &sf, const LightSample &ls,
                                                   const Bool &occluded, TSampler &sampler,
                                                   const SampledWavelengths &swl, SS &ss,
                                                   bool skip_blocked_eval = false) const noexcept {
        auto direct = direct_lighting(it, sf, ls, occluded, sampler, swl, ss,
                                      mis_mode_ != MISMode::ELight, skip_blocked_eval);
        if (mis_mode_ == MISMode::EBSDF) return direct * 0.f;
        return direct;
    }

    [[nodiscard]] SampledSpectrum evaluate_miss(RayState &rs, const Float3 &normal,
                                                const Float &scatter_pdf, const Uint &bounces,
                                                const SampledWavelengths &swl, uint light_samples = 1u,
                                                const Bool *delta_scatter = nullptr) const noexcept;

    [[nodiscard]] Float3 Li(RayState rs, Float scatter_pdf, SampledSpectrum throughput,
                            const HitContext &hc, const RenderEnv &render_env) const noexcept override;
    [[nodiscard]] Float3 Li(RayState rs, Float scatter_pdf, const Uint &max_depth, SampledSpectrum throughput,
                            bool only_direct, const HitContext &hc, const RenderEnv &render_env) const noexcept override;

    void prepare() noexcept override;

    void update_device_data() noexcept override;

    [[nodiscard]] CommandBatch denoise(RealTimeDenoiseInput &input) const noexcept;

    template<typename SF, typename SS>
    static SampledSpectrum direct_lighting(const Interaction &it, const SF &sf, LightSample ls,
                                           Bool occluded, TSampler &sampler,
                                           const SampledWavelengths &swl, SS &ss, bool mis = true,
                                           bool skip_blocked_eval = false);
};

}// namespace vision
