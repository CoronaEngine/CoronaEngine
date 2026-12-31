#pragma once
#include "config.h"
#include "spatial.h"
#include "math/geometry.h"
#include "gpu_runtime/runtime.h"
#include <array>
#include <functional>

namespace vision::relax {
// Local guide flag, outside the prefix validity and encoded motion bits.
inline constexpr uint SplitResidual = 1u << 2u;
inline constexpr uint TruncatedSuffix = 1u << 3u;
inline constexpr uint Transmission = 1u << 4u;
struct Guide {
    float4 position{}; // Virtual world position, positive anchor axial viewZ; w=0 for invalid.
    float4 depth_position{}; // Actual depth anchor in world space; distinct after refraction.
    float4 normal_roughness{};
    float4 diffuse_factor{1.f, 1.f, 1.f, 0.f}, specular_factor{1.f, 1.f, 1.f, 0.f};
    float2 motion{}; // Current minus previous raster coordinates, in pixels.
    uint4 identity{}; // Receiver/prefix hash, material, branch sequence, valid.
};
// Seven dense float4 guide columns. Identity is
// bit-cast, never converted; motion occupies xy of its column. No FP16 storage.
inline constexpr uint GuideColumnCount = 7u;
struct GeometryHistory {
    float4 position{}, normal_roughness{};
    // Noncompact history uses identity.w as the next valid frame stamp.
    uint4 identity{};
};
struct PersistentHistory {
    float4 diffuse{}, specular{}; // Slow RGB and luminance second moment.
    float4 diffuse_fast{}, specular_fast{};
    float2 length_hit{}; // Shared history length and reflection tracking distance.
};
// Shared illumination follows NRD's FP16 storage convention. Only the
// noncompact path uses length_hit. Compact metadata rotates with geometry.
struct PackedHistory {
    uint2 diffuse, specular, diffuse_fast, specular_fast;
    float2 length_hit;
};
struct TemporalData {
    float4 diffuse_fast{}, specular_fast{};
    float4 meta{}; // History length, specular confidence, reflection hitT, curvature.
};
struct FilterParam {
    Settings settings;
    Buffer<float4> guide, positions, normals, identities;
    Texture2D spatial, prev_spatial;
    Buffer<uint4> prev_identity;
    Buffer<uint> compact_meta, prev_meta; // R8 length, R8 confidence and R16F hit distance.
    ByteBuffer prev_guide;
    ByteBuffer prev_history;
    Buffer<TemporalData> history;
    Buffer<float4> base_radiance, composite;
    Buffer<float4> raw_diffuse, raw_specular, output_diffuse, output_specular;
    Buffer<float4> prepass_diffuse, prepass_specular;
    // Compact ReSTIR uses both halves of the FP32 allocations. The noisy
    // pair shares storage with slow history and the fast pair with clamped
    // values. After AntiFirefly the wavelet passes reuse the scratch pairs.
    Buffer<uint2> noisy_d, noisy_s, fast_d, fast_s;
    Buffer<uint> factors; // Half pairs D.rg, D.b/S.r, S.gb and motion.xy in four dense columns.
    uint compact{};
    Buffer<float4> src_diffuse, src_specular, dst_diffuse, dst_specular;
    uint2 size{};
    uint frame{}, history_valid{}, shared_planes{}, compose{}, step{1u}, first{}, last{}, half_resolution_gi{};
    float4x4 world_to_raster{make_float4x4(1.f)}, prev_world_to_raster{make_float4x4(1.f)};
    float4x4 world_to_ray{make_float4x4(1.f)};
    float4x4 prev_ray_to_world{make_float4x4(1.f)};
    float4x4 prev_world_to_view{make_float4x4(1.f)};
    array_float3 camera{}, prev_camera{};
    float unproject{1.f}, framerate_scale{1.f}, disocclusion_threshold{.01f}, jitter_delta{};
    float4 rotator{1.f, 0.f, 0.f, 1.f};
};
}

OC_STRUCT(vision::relax, Guide, position, depth_position, normal_roughness, diffuse_factor, specular_factor, motion, identity) {};
OC_STRUCT(vision::relax, GeometryHistory, position, normal_roughness, identity) {};
OC_STRUCT(vision::relax, PersistentHistory, diffuse, specular, diffuse_fast, specular_fast, length_hit) {};
OC_STRUCT(vision::relax, PackedHistory, diffuse, specular, diffuse_fast, specular_fast, length_hit) {};
OC_STRUCT(vision::relax, TemporalData, diffuse_fast, specular_fast, meta) {};
VISION_GPU_PARAMS(vision::relax, FilterParam, settings, guide, positions, normals, identities, spatial, prev_spatial, prev_identity, compact_meta, prev_meta, prev_guide, prev_history, history,
                base_radiance, composite, raw_diffuse, raw_specular, output_diffuse, output_specular, prepass_diffuse, prepass_specular,
                noisy_d, noisy_s, fast_d, fast_s, factors, compact, src_diffuse, src_specular, dst_diffuse, dst_specular, size, frame, history_valid, shared_planes, compose, step, first, last, half_resolution_gi,
                world_to_raster, prev_world_to_raster, world_to_ray, prev_ray_to_world, prev_world_to_view, camera, prev_camera, unproject, framerate_scale,
                disocclusion_threshold, jitter_delta, rotator) {};

namespace vision::relax {
// The scene adapter and GPU tests execute the same kernels and resource graph.
class Filter {
    uint2 size_{};
    // Only the packed receiver, age/hit and spatial pair survive a compact frame.
    struct CompactGeometry {
        Field2D<float4> identity;
        Field2D<uint> meta;
        Field2D<Spatial> spatial;
        void prepare(Device &device, uint2 size);
        [[nodiscard]] size_t allocated_bytes() const noexcept;
    };
    struct Layer {
        GpuByteBuffer geometry;
        CompactGeometry packed;
        GpuByteBuffer history;
        uint frame{~0u};
    };
    std::array<Layer, 3> layers_;
    Field2D<float4> guide_;
    GpuByteBuffer temporal_data_;
    CompactGeometry current_;
    bool input_packed_{}, compact_{};
    std::array<Field2D<float4>, 2> diffuse_, specular_;
    Field2D<float4> prepass_diffuse_, prepass_specular_;
    Shader<void(FilterParam)> pack_, reconstruct_, prepass_;
    Shader<void(FilterParam)> temporal_, temporal_linear_, temporal_compact_, temporal_moving_;
    Shader<void(FilterParam)> fix_, compact_fix_, clamp_, compact_clamp_, firefly_, compact_firefly_;
    Shader<void(FilterParam)> atrous_first_, atrous_, atrous_last_, compact_first_, compact_atrous_, compact_last_;
    static BufferView<float4> buffer_view(const Field2D<float4> &field) {
        return BufferView<float4>{field.buffer()};
    }
    void compile_modulation(Device &device);
    void compile_prepass(Device &device);
    void compile_temporal(Device &device);
    void compile_history_fix(Device &device);
    void compile_history_clamping(Device &device);
    void compile_atrous(Device &device);

public:
    Settings settings;
    [[nodiscard]] bool pack_to_prepass() const noexcept {
        return settings.reconstruction == 0u && settings.diffuse_prepass == 0.f && settings.specular_prepass == 0.f;
    }
    // The producer determines the scratch layout before it binds its outputs.
    void prepare(Device &device, uint2 size, uint layer_count = 1u,
                 bool shared_planes = false, bool input_packed = false);
    void compile(Device &device);
    void reset() noexcept;
    [[nodiscard]] uint2 resolution() const noexcept { return size_; }
    [[nodiscard]] BufferView<float4> guide_storage() const { return buffer_view(guide_); }
    [[nodiscard]] bool compact() const noexcept { return compact_; }
    [[nodiscard]] const Texture2D &spatial_storage() const { return current_.spatial.texture(); }
    [[nodiscard]] BufferView<float4> geometry_storage() const { return buffer_view(current_.identity); }
    [[nodiscard]] BufferView<float4> packed_diffuse() const { return compact_ ? buffer_view(prepass_diffuse_) : buffer_view(diffuse_[0]); }
    [[nodiscard]] BufferView<float4> packed_specular() const { return compact_ ? buffer_view(prepass_specular_) : buffer_view(specular_[0]); }
    // Full-precision diagnostic views are only meaningful for the unpacked path.
    [[nodiscard]] BufferView<TemporalData> history() const {
        if (layers_[0].history.size() != size_t(size_.x) * size_.y * sizeof(PersistentHistory)) return {};
        return temporal_data_.view().view_as<TemporalData>();
    }
    [[nodiscard]] BufferView<PersistentHistory> persistent_history(uint layer = 0u) const {
        const auto &storage = layers_[layer].history;
        if (storage.size() != size_t(size_.x) * size_.y * sizeof(PersistentHistory)) return {};
        return storage.view().view_as<PersistentHistory>();
    }
    [[nodiscard]] BufferView<float4> prepass_diffuse() const { return buffer_view(prepass_diffuse_); }
    [[nodiscard]] BufferView<float4> prepass_specular() const { return buffer_view(prepass_specular_); }
    [[nodiscard]] size_t allocated_bytes() const noexcept;
    // Evaluation may execute/timestamp each batch in order; normal rendering queues them together.
    using PassSubmit = std::function<void(CommandBatch, string_view)>;
    [[nodiscard]] CommandBatch dispatch(FilterParam param, uint layer = 0u, PassSubmit submit = {});
};
}
