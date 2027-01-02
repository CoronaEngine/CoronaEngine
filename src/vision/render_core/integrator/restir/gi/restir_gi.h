#pragma once

#include "base/integral/path_work_diagnostic.h"
#include "../common.h"
#include "../radiance_storage.h"
#include "restir_gi_denoiser.h"
#include "reservoir.h"
#include "restir_gi_pt.h"
#include "restir_gi_prefix_storage.h"

namespace vision {
struct GIParam {
    uint camera_jitter{1u};
    uint precise_lobes{}, denoiser_di_active{};
    float denoiser_di_factor{}, denoiser_gi_factor{};
    uint max_age{};

    /// spatial
    uint spatial{1};
    uint N{};
    float s_dot{};
    float s_depth{};
    float s_radius{};

    /// temporal
    uint temporal{1};
    uint history_limit{};
    float t_dot{};
    float t_depth{};

    uint restir_gi_bias_correction{1u}, restir_gi_final_visibility{1u}, restir_gi_final_mis{1u};
    uint restir_gi_permutation{1u}, restir_gi_fallback{1u}, restir_gi_vary_age{1u}, restir_gi_boiling{1u};
    float restir_gi_boiling_strength{0.2f};
};

// Each of the two reservoir slices stores 32 bytes per pixel.
struct ReSTIRGIStorage {
    array<uint, 8> words{};
};
static_assert(sizeof(ReSTIRGIStorage) == 32u);
struct ReSTIRGIReservoir {
    GISample sample{};
    float weight{};
    uint M{}, age{};
};
}// namespace vision

VISION_GPU_PARAMS(vision, GIParam, camera_jitter, precise_lobes, denoiser_di_active, denoiser_di_factor, denoiser_gi_factor, max_age, spatial, N,
                s_dot, s_depth, s_radius, temporal, history_limit,
                t_dot, t_depth, restir_gi_bias_correction, restir_gi_final_visibility, restir_gi_final_mis,
                restir_gi_permutation, restir_gi_fallback, restir_gi_vary_age, restir_gi_boiling, restir_gi_boiling_strength){};

OC_STRUCT(vision, ReSTIRGIStorage, words) {};
OC_STRUCT(vision, ReSTIRGIReservoir, sample, weight, M, age) {};

namespace vision::restir_gi {
class NativeLightSampler;
class StandardMaterialInputs;

[[nodiscard]] Uint encode_radiance(const Float3 &rgb) noexcept;
[[nodiscard]] Float3 decode_radiance(const Uint &packed) noexcept;
[[nodiscard]] ReSTIRGIStorageVar pack(const ReSTIRGIReservoirVar &r) noexcept;
[[nodiscard]] ReSTIRGIReservoirVar unpack(const ReSTIRGIStorageVar &r) noexcept;
[[nodiscard]] Float jacobian(const Float3 &receiver, const Float3 &source,
                             const Float3 &position, const Float3 &normal) noexcept;
[[nodiscard]] Bool validate_jacobian(Float &value) noexcept;
[[nodiscard]] Bool combine(ReSTIRGIReservoirVar &out, const ReSTIRGIReservoirVar &source,
                           const Float &random, const Float &target) noexcept;
void finalize(ReSTIRGIReservoirVar &r, const Float &numerator, const Float &denominator) noexcept;
[[nodiscard]] Float mis_initial_weight(const Float3 &true_f, const Float3 &rough_f) noexcept;
}// namespace vision::restir_gi

template<>
struct ocarina::FieldCodec<vision::ReSTIRGIReservoir> {
    using storage_type = vision::ReSTIRGIStorage;

    [[nodiscard]] static auto encode(const vision::ReSTIRGIReservoirVar &r) noexcept {
        return vision::restir_gi::pack(r);
    }
    [[nodiscard]] static auto decode(const vision::ReSTIRGIStorageVar &value) noexcept {
        return vision::restir_gi::unpack(value);
    }
};

namespace vision {
class ReSTIRGI final : public ReSTIR {
    SP<ScreenBuffer> radiance_{make_shared<ScreenBuffer>("ReSTIRGI::radiance_")};
    restir::RegisteredField<ReSTIRGICandidate> samples_{pipeline()->bindless_array()};
    mutable restir::RegisteredField<uint2> raw_radiance_{pipeline()->bindless_array()};
    bool compact_radiance_{};
    bool radiance_prepared_{};
    bool retain_raw_{true};
    uint resolution_divisor_{1u};
    [[nodiscard]] uint2 sampling_extent(uint2 full) const noexcept {
        return half_resolution() ? make_uint2((full.x + 1u) / 2u, (full.y + 1u) / 2u) : full;
    }
    void upsample(const Uint2 &pixel, const Uint &index, const Uint &frame, const Uint2 &grid,
                  const Bool &settled) const noexcept;
    void allocate_samples() noexcept;
    void resize_sampling_grid() noexcept;
    [[nodiscard]] Uint2 sample_pixel(const Uint2 &cell, const Uint &frame) const noexcept;
    [[nodiscard]] Uint sample_index(const Uint2 &pixel) const noexcept;
    [[nodiscard]] restir_gi::NativeReblurStorage half_signals() const noexcept;
    mutable restir::ScreenField<float4> half_diffuse_, half_specular_;
    Shader<void(GIParam, uint, uint2, uint)> resolve_shader_;
    std::string unsupported_backend_;
    // Endpoint position or miss direction in xyz, proposal PDF in w.
    restir::RegisteredField<float4> restir_gi_proposals_{pipeline()->bindless_array()};
    restir::RegisteredField<float4> restir_gi_bypass_{pipeline()->bindless_array()};
    SP<restir_gi::NativeLightSampler> restir_gi_lights_;
    SP<restir_gi::StandardMaterialInputs> restir_gi_materials_;
    restir::RegisteredField<uint4> restir_gi_prefix_planes_{pipeline()->bindless_array()};
    restir::RegisteredField<uint2> restir_gi_prefix_headers_{pipeline()->bindless_array()};
    restir::RegisteredField<float4> restir_gi_prefix_stable_{pipeline()->bindless_array()};
    restir::RegisteredField<ReSTIRGIPrefixAux> restir_gi_prefix_aux_{pipeline()->bindless_array()};
    Shader<void(GBufferParam, uint, ReSTIRGICameraParam)> restir_gi_prefix_build_;
    Shader<void(uint, uint, float, uint)> restir_gi_initial_samples_;
    optional<Shader<void(uint, uint, float, uint)>> restir_gi_camera_samples_;
    ocarina::GpuBuffer<path_cost::PathWorkCounters> path_work_counters_;
    bool native_reblur_enabled_{};
    std::string backend_error_;
    mutable restir::ScreenField<float4> native_reblur_diffuse_, native_reblur_specular_;
    mutable restir::ScreenField<float> native_reblur_motion_y_;

    restir::RegisteredField<ReSTIRGIReservoir> reservoirs_{pipeline()->bindless_array()};
    RegistrableBuffer<float2> neighbors_{pipeline()->bindless_array()};
    restir::RegisteredField<uint> surfaces_{pipeline()->bindless_array()};
    bool compact_receivers_{};
    RegistrableBuffer<ReSTIRGIPTReference> references_{pipeline()->bindless_array()};
    Shader<void(GIParam, uint, uint2)> temporal_shader_;
    Shader<void(GIParam, uint, uint2)> spatial_shader_;
    Shader<void(uint)> pt_validation_;
    GpuBuffer<float4> pt_validation_output_;
    mutable bool pt_validation_pending_{};
    uint2 extent_{};
    mutable ReSTIRGICameraParam previous_camera_{};
    mutable uint64_t previous_visibility_{};
    mutable uint transmission_history_limit_{};
    mutable uint stationary_frames_{};
    mutable uint previous_frame_{InvalidUI32}, previous_jitter_{InvalidUI32};

public:
    [[nodiscard]] ReSTIRGIPrefixAuxVar prefix_aux(const Uint &index) const noexcept {
        return restir_gi_prefix_aux_.read(index);
    }
    [[nodiscard]] restir_gi::PrefixStorage prefix_storage() const noexcept {
        auto &bindings = pipeline()->bindless_array();
        // Build and Fill reuse their kernels after a resize. Each dispatch
        // covers the current image, which is the stride between plane layers.
        const Uint2 extent = dispatch_dim().xy();
        const Uint slot = restir_gi_prefix_planes_.index_var();
        return {bindings.buffer_var<ReSTIRGIPrefixPlane>(slot),
                bindings.buffer_var<ReSTIRGICompactPrefix>(slot), bindings.buffer_var<uint4>(slot), compact_prefix(),
                {bindings.buffer_var<uint2>(restir_gi_prefix_headers_.index_var())},
                bindings.buffer_var<float4>(restir_gi_prefix_stable_.index_var()), extent.x * extent.y, native_reblur_storage()};
    }

private:
    void allocate_compact_radiance() noexcept;
    void allocate_bypass() noexcept;
    void prepare_proposals() noexcept;
    [[nodiscard]] bool uses_relax() const noexcept;
    [[nodiscard]] bool compact_prefix() const noexcept;
    void prepare_prefix_planes() noexcept;
    void prepare_restir_gi_candidate_buffers() noexcept;
    void prepare_native_reblur_buffers() noexcept;

    [[nodiscard]] static TSampler &sampler() noexcept { return renderer().sampler(); }
    void prepare_reuse_buffers(bool layout_changed) noexcept;
    void allocate_reservoirs() noexcept;
    void allocate_receivers() noexcept;
    void resize_reuse_buffers(uint2 resolution) noexcept;
    void reset_history() noexcept;
    void compile_denoiser_passes() noexcept;
    void write_pt_surface(const Uint &index, const restir_gi::PTSurfaceView &surface) const noexcept;
    [[nodiscard]] GIParam construct_param() const noexcept;
    [[nodiscard]] CommandBatch dispatch_reuse(uint frame, GIParam param) const noexcept;

    using ReservoirCodec = FieldCodec<ReSTIRGIReservoir>;
    [[nodiscard]] Uint reservoir_slot(uint slice) const noexcept;
    [[nodiscard]] ReSTIRGIReservoirVar read(const Uint &index, uint slice) const noexcept;
    void write(const Uint &index, uint slice, const ReSTIRGIReservoirVar &r) const noexcept;
    [[nodiscard]] ReSTIRGIReservoirVar candidate(const Uint &index,
                                               const Interaction &receiver) const noexcept;
    [[nodiscard]] Float target(const restir_gi::PTSurfaceView &receiver, const ReSTIRGIReservoirVar &r,
                               const MaterialEvaluator *evaluator = nullptr) const noexcept;
    [[nodiscard]] Bool similar(const restir_gi::PTSurfaceView &a, const restir_gi::PTSurfaceView &b,
                               const Float &normal_threshold, const Float &depth_threshold,
                               const Float &expected_depth) const noexcept;
    [[nodiscard]] restir_gi::PTSurfaceView read_pt_surface(const Uint &index, const Uint &frame, bool previous = false) const noexcept;
    void initialize(const Uint &frame, const Uint2 &pixel) const noexcept;
    void compile_temporal() noexcept;
    void compile_pt_validation() noexcept;

public:
    struct DirectSignals {
        Float4 diffuse, specular, bypass;
    };
    // Consumed during shader construction only. DI owns the material and light bindings.
    using DirectShading = std::function<DirectSignals(const Uint &, const Uint2 &, const Uint &)>;
    void compile_initial_samples(const AreaLightPoint &area_point = {}) noexcept;
    void compile_spatial(const DirectShading &shade_direct = {});
    ReSTIRGI() = default;
    ReSTIRGI(IntegratorPtr integrator, const ParameterSet &desc);
    [[nodiscard]] DataWrap settings() const {
        auto value = ReSTIR::settings();
        value["resolution_divisor"] = resolution_divisor_;
        return value;
    }
    void set_settings(const DataWrap &settings) {
        ReSTIR::set_settings(settings);
        resolution_divisor_ = settings["resolution_divisor"].get<uint>();
    }
    [[nodiscard]] bool sampling_grid_changed() const noexcept {
        const auto grid = sampling_extent(pipeline()->resolution());
        return reservoirs_.has_registered() && (extent_.x != grid.x || extent_.y != grid.y);
    }
    // The standalone/raw path exports a full-resolution estimate for every pixel.
    [[nodiscard]] bool half_resolution() const noexcept { return !retain_raw_ && resolution_divisor_ == 2u; }
    OC_MAKE_MEMBER_GETTER(radiance, &)
    [[nodiscard]] float factor() const noexcept { return open() ? factor_ : 0.f; }
    void prepare(bool compact_radiance = false, bool retain_raw = true) noexcept;
    void set_compact_radiance(bool compact, bool retain_raw = true) noexcept;
    OC_MAKE_MEMBER_GETTER(retain_raw, )
    OC_MAKE_MEMBER_GETTER(compact_radiance, )
    OC_MAKE_MEMBER_GETTER(raw_radiance, &)
    [[nodiscard]] Float4 read_radiance(const Uint &index) const noexcept {
        if (!retain_raw_) return make_float4(0.f);
        return compact_radiance_ ? unpack_restir_radiance(raw_radiance_.read(index)) : radiance_->read(index);
    }
    void write_radiance(const Uint &index, const Float4 &value) const noexcept {
        if (!retain_raw_) return;
        if (compact_radiance_) raw_radiance_.write(index, pack_restir_radiance(value));
        else radiance_->write(index, value);
    }
    [[nodiscard]] vector<float4> download_radiance() const noexcept;
    void download_storage(vector<GISample> &samples, vector<GIReservoir> &reservoirs) const noexcept;
    void compile(bool refresh_lighting = false) noexcept;
    [[nodiscard]] const char *backend_incompatibility() const noexcept {
        return backend_error_.empty() ? nullptr : backend_error_.c_str();
    }
    // Caller drains the stream and activates this scene's GPU context before a
    // mode switch. An enabled switch recompiles only private Build/Fill/Final.
    [[nodiscard]] bool split_native_reblur() const noexcept;
    bool set_native_reblur_enabled(bool enabled) noexcept;
    OC_MAKE_MEMBER_GETTER(native_reblur_enabled, )
    [[nodiscard]] BufferView<float4> native_reblur_diffuse(uint layer) const noexcept {
        return native_reblur_diffuse_.view(size_t(layer) * pipeline()->pixel_num(), pipeline()->pixel_num());
    }
    [[nodiscard]] BufferView<float4> native_reblur_specular(uint layer) const noexcept {
        return native_reblur_specular_.view(size_t(layer) * pipeline()->pixel_num(), pipeline()->pixel_num());
    }
    [[nodiscard]] BufferView<float4> native_reblur_bypass() const noexcept { return restir_gi_prefix_stable_.view(); }
    [[nodiscard]] BufferView<std::byte> native_reblur_prefix() const noexcept {
        return restir_gi_prefix_planes_.view().view_as<std::byte>();
    }
    [[nodiscard]] BufferView<uint2> native_reblur_headers() const noexcept {
        return restir_gi_prefix_headers_.view();
    }
    [[nodiscard]] BufferView<float> native_reblur_motion_y() const noexcept {
        return native_reblur_motion_y_.view();
    }
    [[nodiscard]] size_t di_position_count() const noexcept {
        // Ten uint4 positions align the next view to both 20 B DI and 32 B GI records.
        return ((size_t(pipeline()->pixel_num()) + 9u) / 10u) * 10u;
    }
    [[nodiscard]] size_t di_region_size() const noexcept {
        const size_t count = size_t(extent_.x) * extent_.y;
        return reservoirs_.size() > count * 2u ? (reservoirs_.size() - count) / 2u : 0u;
    }
    [[nodiscard]] auto di_storage() const noexcept {
        return reservoirs_.view(0u, 2u * di_region_size()).view_as<uint4>();
    }
    [[nodiscard]] ocarina::ByteBuffer native_reblur_guide_scratch(uint frame, bool secondary) const noexcept {
        if (secondary) {
            // Temporal reuse has finished reading the previous receiver slice.
            // Current receivers occupy the opposite parity and survive to next frame.
            const auto offset = (frame & 1u) * (surfaces_.size() / 2u);
            return ocarina::ByteBuffer{surfaces_.view(offset, pipeline()->pixel_num() * (sizeof(reblur::CompactGuide) / sizeof(uint))).descriptor()};
        }
        // Spatial has consumed all temporal neighbors. Slice 1 must survive for next frame.
        return ocarina::ByteBuffer{reservoirs_.view(((frame & 1u) ^ 1u) * di_region_size(), pipeline()->pixel_num()).descriptor()};
    }
    [[nodiscard]] restir_gi::NativeReblurStorage native_reblur_storage() const noexcept {
        return native_reblur_enabled_ ? restir_gi::NativeReblurStorage{&native_reblur_diffuse_, &native_reblur_specular_,
            &native_reblur_motion_y_, pipeline()->pixel_num()} : restir_gi::NativeReblurStorage{};
    }
    [[nodiscard]] const restir_gi::NativeLightSampler &restir_gi_lights() const noexcept { return *restir_gi_lights_; }
    [[nodiscard]] restir_gi::StandardMaterialInputs &restir_gi_materials() const noexcept { return *restir_gi_materials_; }
    void update_resolution(ocarina::uint2 res) noexcept override;
    [[nodiscard]] CommandBatch dispatch_build(uint frame_index, bool di_active) const noexcept;
    [[nodiscard]] CommandBatch dispatch_initial(uint frame_index, bool di_active, float gi_factor) const noexcept;
    [[nodiscard]] CommandBatch dispatch_final(uint frame_index, bool precise_lobes, float di_factor, float gi_factor,
                                              bool di_active) const noexcept;
};
}// namespace vision
