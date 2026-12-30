#include "filter.h"
#include <algorithm>

namespace vision::relax {
void Filter::reset() noexcept {
    for (auto &layer : layers_) layer.frame = ~0u;
}

void Filter::prepare(Device &device, uint2 size, uint layer_count, bool shared_planes) {
    const size_t stride = shared_planes ? sizeof(PackedHistory) : sizeof(PersistentHistory);
    const uint n = size.x * size.y;
    if (size_.x != size.x || size_.y != size.y) {
        size_ = size;
        reset();
        guide_ = device.create_field2d<float4>(size, Storage::Buffer, "RELAX current guide columns", n * GuideColumnCount);
        static_assert(sizeof(TemporalData) == sizeof(GeometryHistory));
        temporal_data_ = device.create_byte_buffer(n * sizeof(TemporalData), "RELAX current temporal metadata");
        prepass_diffuse_ = device.create_field2d<float4>(size, Storage::Buffer, "RELAX prepass diffuse");
        prepass_specular_ = device.create_field2d<float4>(size, Storage::Buffer, "RELAX prepass specular");
        for (uint i = 0; i < 2; ++i) {
            diffuse_[i] = device.create_field2d<float4>(size, Storage::Buffer, "RELAX diffuse scratch");
            specular_[i] = device.create_field2d<float4>(size, Storage::Buffer, "RELAX specular scratch");
        }
        for (auto &layer : layers_) { layer.geometry = {}; layer.history = {}; }
    }
    for (uint i = 0; i < layers_.size(); ++i) {
        auto &layer = layers_[i];
        if (i >= std::min(layer_count, 3u)) {
            layer.geometry = {}; layer.history = {}; layer.frame = ~0u;
        } else if (layer.history.size() != n * stride) {
            layer.geometry = device.create_byte_buffer(n * sizeof(GeometryHistory), "RELAX previous layer geometry");
            layer.history = device.create_byte_buffer(n * stride, "RELAX previous layer histories");
            layer.frame = ~0u;
        }
    }
}

void Filter::compile(Device &device) {
    compile_modulation(device);
    compile_prepass(device);
    compile_temporal(device);
    compile_history_fix(device);
    compile_history_clamping(device);
    compile_atrous(device);
    reset();
}

size_t Filter::allocated_bytes() const noexcept {
    size_t bytes = guide_.buffer().size_in_byte() + temporal_data_.size_in_byte() +
        prepass_diffuse_.buffer().size_in_byte() + prepass_specular_.buffer().size_in_byte();
    for (uint i = 0; i < 2u; ++i) bytes += diffuse_[i].buffer().size_in_byte() + specular_[i].buffer().size_in_byte();
    for (const auto &layer : layers_) bytes += layer.geometry.size_in_byte() + layer.history.size_in_byte();
    return bytes;
}

CommandBatch Filter::dispatch(FilterParam p, uint layer, PassSubmit submit, bool input_packed) {
    auto &state = layers_[layer];
    p.size = size_; p.settings = settings;
    p.disocclusion_threshold += (1.f + p.jitter_delta) / float(size_.y);
    p.history_valid &= state.frame != ~0u && state.frame + 1u == p.frame;
    p.guide = guide_.buffer(); p.prev_guide = state.geometry.descriptor();
    p.prev_history = state.history.descriptor(); p.history = temporal_data_.view().view_as<TemporalData>().descriptor();
    p.prepass_diffuse = prepass_diffuse_.buffer(); p.prepass_specular = prepass_specular_.buffer();
    p.compact = p.shared_planes && input_packed && pack_to_prepass();
    p.history_valid &= state.compact == p.compact;
    const size_t n = size_t(size_.x) * size_.y;
    auto geometry = p.compact ? geometry_storage() : guide_storage();
    p.positions = geometry.view(0u, n).descriptor();
    p.normals = geometry.view((p.compact ? 1u : 2u) * n, n).descriptor();
    p.identities = geometry.view((p.compact ? 2u : 6u) * n, n).descriptor();
    p.spatial = geometry.view(n, n).view_as<uint2>().descriptor();
    p.prev_spatial = state.geometry.view().view_as<float4>().view(n, n).view_as<uint2>().descriptor();
    p.compact_meta = geometry.view(0u, n).view_as<uint>().descriptor();
    p.prev_meta = state.geometry.view().view_as<uint>().descriptor();
    p.noisy_d = buffer_view(prepass_diffuse_).view_as<uint2>().descriptor();
    p.noisy_s = buffer_view(prepass_specular_).view_as<uint2>().descriptor();
    p.fast_d = buffer_view(diffuse_[1]).view_as<uint2>().descriptor();
    p.fast_s = buffer_view(specular_[1]).view_as<uint2>().descriptor();
    p.factors = guide_storage().view(3u * n, n).view_as<uint>().descriptor();
    auto bind = [&](uint src, uint dst) {
        p.src_diffuse = diffuse_[src].buffer(); p.src_specular = specular_[src].buffer();
        p.dst_diffuse = diffuse_[dst].buffer(); p.dst_specular = specular_[dst].buffer();
    };
    CommandBatch commands;
    auto emit = [&](CommandBatch command, string_view name) {
        if (submit) { CommandBatch batch; batch << command; submit(batch, name); }
        else commands << command;
    };
    bind(1u, 0u);
    if (!input_packed) emit(pack_(p).dispatch(size_), "Pack");
    uint src = 0u;
    if (settings.reconstruction != 0u) {
        bind(src, src ^ 1u); emit(reconstruct_(p).dispatch(size_), "HitDistReconstruction"); src ^= 1u;
    }
    bind(src, src ^ 1u);
    if (!(input_packed && p.shared_planes && pack_to_prepass())) emit(prepass_(p).dispatch(size_), "PrePass");
    // Temporal reads prepass_* and publishes slow and fast illumination
    // directly to the two scratch pairs for shared planes.
    bind(1u, 0u);
    // The fixed-eye shader also checks motion, depth and receiver identity per
    // pixel. A moving secondary receiver still takes the full reprojection path.
    const bool moved = p.camera != p.prev_camera;
    if (p.compact && layer == 0u && !p.history_valid) {
        // First dispatch prepares the active pipeline. Prepare its counterpart
        // asynchronously so starting or stopping the camera won't stall submission.
        (moved ? temporal_compact_ : temporal_moving_).prewarm_compute();
    }
    auto &temporal_pass = p.compact ? (moved ? temporal_moving_ : temporal_compact_)
                                    : (p.shared_planes ? temporal_linear_ : temporal_);
    emit(temporal_pass(p).dispatch(size_), "TemporalAccumulation");
    bind(0u, 1u);
    emit((p.compact ? compact_fix_ : fix_)(p).dispatch(size_), "HistoryFix");
    // All lanes must reach the shared tile barrier, even at a partial edge.
    const auto padded = make_uint2((size_.x + 15u) & ~15u, (size_.y + 7u) & ~7u);
    emit((p.compact ? compact_clamp_ : clamp_)(p).dispatch(padded), "HistoryClamping");
    src = 0u;
    if (settings.anti_firefly != 0u) {
        emit(firefly_(p).dispatch(size_), "AntiFirefly"); src = 1u;
    }
    const uint iterations = std::clamp(settings.atrous_iterations, 2u, 8u);
    for (uint i = 0u; i < iterations; ++i) {
        bind(src, src ^ 1u); p.step = 1u << i; p.first = i == 0u; p.last = i + 1u == iterations;
        // Prepass and fast history have been consumed. Reuse their FP16
        // views for the wavelet ping-pong, keeping persistent history intact.
        if (p.compact) {
            p.noisy_d = buffer_view(diffuse_[src]).view_as<uint2>().descriptor();
            p.noisy_s = buffer_view(specular_[src]).view_as<uint2>().descriptor();
            p.fast_d = buffer_view(diffuse_[src ^ 1u]).view_as<uint2>().descriptor();
            p.fast_s = buffer_view(specular_[src ^ 1u]).view_as<uint2>().descriptor();
        }
        const string name = i == 0u ? "AtrousFirstAndGeometry" : "Atrous" + std::to_string(p.step) + (p.last ? "AndUnpack" : "");
        auto &pass = p.compact ? (i == 0u ? compact_first_ : p.last ? compact_last_ : compact_atrous_)
                               : (i == 0u ? atrous_first_ : p.last ? atrous_last_ : atrous_);
        emit(pass(p).dispatch(size_), name);
        src ^= 1u;
    }
    // Rotate geometry and compact temporal metadata together. The next
    // frame can reuse the packed age/hit directly without a second copy.
    if (p.compact) std::swap(temporal_data_, state.geometry);
    state.compact = p.compact;
    state.frame = p.frame;
    return commands;
}
}
