//
// Created by Zero on 2024/2/17.
//

#pragma once

#include "dsl/dsl.h"
#include "base/node.h"
#include "sensor.h"
#include "tonemapper.h"
#include "base/scattering/interaction.h"
#include "visualizer.h"
#include "gpu_runtime/scene_data.h"
#include "base/using.h"
#include "base/shape.h"
#include <memory>

namespace vision {
class GeometryGpuResource;

/// use for pingpong
template<typename T>
requires is_integral_expr_v<T>
[[nodiscard]] inline T prev_index(const T &frame_index) noexcept { return frame_index & 1; }
template<typename T>
requires is_integral_expr_v<T>
[[nodiscard]] inline T cur_index(const T &frame_index) noexcept { return (frame_index + 1) & 1; }

template<typename TPixel, typename Func>
requires is_general_int_vector2_v<remove_device_t<TPixel>>
void foreach_neighbor(const TPixel &pixel, Func func, const Int2 &radius = make_int2(1)) {
    Int2 cur_pixel = make_int2(pixel);
    Int2 res = make_int2(dispatch_dim().xy());
    Int x_start = cur_pixel.x - radius.x;
    x_start = max(0, x_start);
    Int x_end = cur_pixel.x + radius.x;
    x_end = min(x_end, res.x - 1);
    Int y_start = cur_pixel.y - radius.y;
    y_start = max(0, y_start);
    Int y_end = cur_pixel.y + radius.y;
    y_end = min(y_end, res.y - 1);
    $for(Int x = x_start; x < x_end + 1; ++x) {
        $for(Int y = y_start; y < y_end + 1; ++y) {
            func(make_int2(x, y));
        };
    };
}

class Sensor;

class ScreenBuffer : public RegistrableManaged<float4>,
                     public enable_shared_from_this<ScreenBuffer> {
public:
    using manager_type = ocarina::map<string, SP<ScreenBuffer>>;
    using RegistrableManaged<float4>::RegistrableManaged;
    using Super = RegistrableManaged<float4>;

public:
    ScreenBuffer() = default;
    explicit ScreenBuffer(string key) : Super() {
        name_ = std::move(key);
    }
    [[nodiscard]] const Super &super() const { return *this; }
    [[nodiscard]] Super &super() { return *this; }
    void update_resolution(uint2 res, Device &device) noexcept;
};
}// namespace vision

namespace vision {
struct RayData {
    float4 org_ior{};
    float4 dir_medium{};
    float2 clip_range{0.f, ray_t_max};
};
}// namespace vision
// clang-format off
OC_STRUCT(vision, RayData, org_ior,dir_medium,clip_range) {
    [[nodiscard]] Float3 origin() const noexcept { return org_ior.xyz(); }
    void set_origin(const Float3 &val) noexcept { org_ior.xyz() = val; }
    [[nodiscard]] Float3 direction() const noexcept { return dir_medium.xyz(); }
    void set_direction(const Float3 &val) noexcept { dir_medium.xyz() = val; }
    [[nodiscard]] Float ior() const noexcept { return org_ior.w; }
    void set_ior(const Float &ior) noexcept { org_ior.w = ior; }
    [[nodiscard]] Bool in_medium() const noexcept { return medium_id() != InvalidUI32; }
    [[nodiscard]] Uint medium_id() const noexcept { return as<uint>(dir_medium.w); }
    void set_medium(const Uint &id) noexcept { dir_medium.w = as<float>(id); }
    [[nodiscard]] RayVar to_ray() const noexcept {
        RayVar ray = ocarina::make_ray(origin(), direction(), clip_range.y);
        ray.org_min.w = clip_range.x;
        return ray;
    }
    void from_ray(const RayVar &ray) noexcept {
        set_origin(ray->origin());
        set_direction(ray->direction());
        clip_range = make_float2(ray->t_min(), ray->t_max());
    }
    [[nodiscard]] vision::RayState to_ray_state() const noexcept {
        return {.ray = to_ray(), .ior = ior(), .medium = medium_id()};
    }
    void from_ray_state(const vision::RayState &rs) noexcept {
        from_ray(rs.ray);
        set_ior(rs.ior);
        set_medium(rs.medium);
    }
};
// clang-format on

namespace vision {
// ReSTIR reads through this accessor. PT and light-field kernels use the
// original RayData parameter directly and keep their full representation.
class PrimaryRayBuffer final : public RegistrableBuffer<RayData> {
public:
    RegistrableBuffer<Ray> compact;
    [[nodiscard]] size_t size() const noexcept {
        return compact.size() ? compact.size() : RegistrableBuffer<RayData>::size();
    }
    [[nodiscard]] RayDataVar read(const Uint &index) const noexcept;
};

struct GBufferParam {
    uint frame_index{};
    uint camera_jitter{1u};
    Buffer<TriangleHit> visibility_buffer;
    Buffer<float2> motion_vectors;
    Buffer<RayData> rays;
    Buffer<InstanceData> previous_instances;
    Buffer<SkinningVertex> skinning_vertices;
    Buffer<uint4> previous_skinning_ranges;
    Buffer<float4x4> previous_skinning_matrices;
    Buffer<float> motion_depth;
    uint motion_history_valid{};
};
}// namespace vision

VISION_GPU_PARAMS(vision, GBufferParam, frame_index, camera_jitter, visibility_buffer, motion_vectors, rays,
                previous_instances, skinning_vertices, previous_skinning_ranges, previous_skinning_matrices,
                motion_depth, motion_history_valid){};

namespace vision {

class FrameBuffer;

class GBufferCallback {
private:
    FrameBuffer *callback_owner_{};
    friend class FrameBuffer;

protected:
    void restore_callback(const GBufferCallback &previous,
                          const SP<GBufferCallback> &replacement) noexcept;

public:
    virtual void compute_GBuffer(const RayState &rs, const Interaction &it) noexcept = 0;
};

class FrameBuffer : public Node, public GUIRenderable, public EncodedObject, public Observer {
public:
    static constexpr auto motion_guides = "Vision motion, jitter, distance";
    static constexpr auto final_result = "FrameBuffer::final_result";

protected:
    [[nodiscard]] static size_t device_size(const PrimaryRayBuffer &buffer) {
        return buffer.size();
    }

    template<typename T>
    [[nodiscard]] static size_t device_size(const RegistrableBuffer<T> &buffer) {
        return buffer.size();
    }

    template<typename T>
    [[nodiscard]] static size_t device_size(const RegistrableManaged<T> &buffer) {
        return buffer.device_buffer().size();
    }

protected:
    Shader<void(GBufferParam, Buffer<float4>)> compute_geom_;
    Shader<void(Buffer<TriangleHit>, uint2, uint)> compute_hit_;
    Shader<void(Buffer<float4>, Buffer<float4>, uint)> accumulate_;
    Shader<void(Buffer<float4>, Texture2D, float)> tone_mapping_;

protected:
    string cur_view_{final_result};
    ScreenBuffer::manager_type screen_buffers_;
    Shader<void(Texture2D, Texture2D)> gamma_correct_;

    vector<weak_ptr<GBufferCallback>> gbuffer_callbacks_;

    SP<Visualizer> visualizer_{make_shared<Visualizer>()};

    vector<float4> window_buffer_;

    uint2 resolution_;
    bool stable_plane_buffers_enabled_{};
    bool stable_plane_history_retained_{true};
    bool compact_coverage_history_{};
    bool stable_raw_outputs_retained_{true};
    Box2f screen_window_;
    EncodedData<uint> accumulation_;
    TToneMapper tone_mapper_{};
    EncodedData<float> exposure_{};

#define VS_MAKE_BUFFER(Type, buffer_name, count)                            \
protected:                                                                  \
    Type buffer_name##_;                                                    \
                                                                            \
public:                                                                     \
    OC_MAKE_MEMBER_GETTER(buffer_name, &)                                   \
    void prepare_##buffer_name() noexcept {                                 \
        init_buffer(buffer_name##_, "FrameBuffer::" #buffer_name, count);   \
    }                                                                       \
    void reset_##buffer_name() noexcept {                                   \
        reset_buffer(buffer_name##_, "FrameBuffer::" #buffer_name, count);  \
    }                                                                       \
    [[nodiscard]] uint buffer_name##_base() const noexcept {                \
        return buffer_name##_.index().hv();                                 \
    }                                                                       \
    [[nodiscard]] size_t buffer_name##_size() const noexcept {              \
        return device_size(buffer_name##_);                                 \
    }                                                                       \
    void destroy_##buffer_name() noexcept {                                 \
        buffer_name##_ = {};                                                \
    }                                                                       \
    void auto_manage_##buffer_name(bool cond) {                             \
        size_t size = buffer_name##_size();                                 \
        if (cond && size == 0) {                                            \
            prepare_##buffer_name();                                        \
        } else if (!cond && size > 0) {                                     \
            destroy_##buffer_name();                                        \
        }                                                                   \
    }                                                                       \
    [[nodiscard]] ByteBufferView buffer_name##_byte_view() const noexcept { \
        return ByteBufferView{ocarina::ByteBuffer{buffer_name##_.descriptor()}}; \
    }

    // Horizon encodes the offset in both bindless and parameter descriptors.
    // Bound each view to one frame. Without history both parities use slot zero.
#define VS_MAKE_DOUBLE_BUFFER(Type, buffer_name)                                                                              \
    VS_MAKE_BUFFER(Type, buffer_name, 2)                                                                                      \
    template<typename T>                                                                                                      \
    requires is_integral_expr_v<T>                                                                                            \
    [[nodiscard]] T prev_##buffer_name##_index(const T &frame_index) const noexcept {                                         \
        if constexpr (is_dsl_v<T>) {                                                                                         \
            return prev_index(frame_index) + buffer_name##_.index_var();                                                    \
        } else {                                                                                                            \
            return prev_index(frame_index) + buffer_name##_base();                                                          \
        }                                                                                                                   \
    }                                                                                                                         \
    template<typename T>                                                                                                      \
    requires is_integral_expr_v<T>                                                                                            \
    [[nodiscard]] T cur_##buffer_name##_index(const T &frame_index) const noexcept {                                          \
        if constexpr (is_dsl_v<T>) {                                                                                         \
            return cur_index(frame_index) + buffer_name##_.index_var();                                                     \
        } else {                                                                                                            \
            return cur_index(frame_index) + buffer_name##_base();                                                           \
        }                                                                                                                   \
    }                                                                                                                         \
    [[nodiscard]] auto prev_##buffer_name##_view(uint frame_index) const noexcept {                                           \
        const uint slot = buffer_name##_.size() == frame_buffer_size() ? 0u : prev_index(frame_index);                       \
        return buffer_name##_.view(slot * frame_buffer_size(), frame_buffer_size());                                         \
    }                                                                                                                         \
    [[nodiscard]] auto cur_##buffer_name##_view(uint frame_index) const noexcept {                                            \
        const uint slot = buffer_name##_.size() == frame_buffer_size() ? 0u : cur_index(frame_index);                        \
        return buffer_name##_.view(slot * frame_buffer_size(), frame_buffer_size());                                         \
    }                                                                                                                         \
    [[nodiscard]] auto prev_##buffer_name##_var(const Uint &frame_index) const noexcept {                                     \
        return bindless_array().buffer_var<decltype(buffer_name##_)::element_type>(prev_##buffer_name##_index(frame_index));  \
    }                                                                                                                         \
    [[nodiscard]] auto cur_##buffer_name##_var(const Uint &frame_index) const noexcept {                                      \
        return bindless_array().buffer_var<decltype(buffer_name##_)::element_type>(cur_##buffer_name##_index(frame_index));   \
    }                                                                                                                         \
    [[nodiscard]] auto prev_##buffer_name##_byte_view(uint frame_index) const noexcept {                                      \
        return ByteBufferView{ocarina::ByteBuffer{prev_##buffer_name##_view(frame_index).descriptor()}};                    \
    }                                                                                                                         \
    [[nodiscard]] auto cur_##buffer_name##_byte_view(uint frame_index) const noexcept {                                       \
        return ByteBufferView{ocarina::ByteBuffer{cur_##buffer_name##_view(frame_index).descriptor()}};                     \
    }

    VS_MAKE_BUFFER(RegistrableBuffer<StablePlaneData>, stable_planes, 3)
    VS_MAKE_BUFFER(RegistrableBuffer<StablePlaneHistory>, stable_plane_history, 3)
    VS_MAKE_BUFFER(RegistrableBuffer<float4>, stable_direct, 3)
    VS_MAKE_BUFFER(RegistrableBuffer<float4>, stable_indirect, 3)
    VS_MAKE_BUFFER(RegistrableBuffer<float4>, stable_radiance, 1)
    VS_MAKE_BUFFER(RegistrableBuffer<uint>, stable_dominant, 1)
    [[nodiscard]] auto cur_stable_planes_view(uint) const noexcept { return stable_planes_.view(); }
    [[nodiscard]] auto prev_stable_planes_view(uint) const noexcept { return stable_plane_history_.view(); }
    [[nodiscard]] auto cur_stable_planes_view(uint, uint layer) const noexcept {
        return stable_planes_.view(layer * frame_buffer_size(), frame_buffer_size());
    }
    [[nodiscard]] auto prev_stable_planes_view(uint, uint layer) const noexcept {
        return stable_plane_history_.view(layer * frame_buffer_size(), frame_buffer_size());
    }
    [[nodiscard]] auto cur_stable_planes_var(const Uint &) const noexcept {
        return bindless_array().buffer_var<StablePlaneData>(stable_planes_.index_var());
    }
    // Preserve registered slots for compiled kernels while disabled. A single
    // element per view is enough; no disabled pass may access these buffers.
    // Current records remain complete; only consumers opt out of history.
    void manage_stable_plane_buffers(bool enabled, bool retain_history = true,
                                    bool compact_coverage_history = false, bool retain_raw_outputs = true) noexcept;
    OC_MAKE_MEMBER_GETTER(stable_plane_history_retained, )
    OC_MAKE_MEMBER_GETTER(compact_coverage_history, )
    OC_MAKE_MEMBER_GETTER(stable_raw_outputs_retained, )
    [[nodiscard]] auto stable_direct_view(uint layer) const noexcept {
        return stable_direct_.view(layer * frame_buffer_size(), frame_buffer_size());
    }
    [[nodiscard]] auto stable_indirect_view(uint layer) const noexcept {
        return stable_indirect_.view(layer * frame_buffer_size(), frame_buffer_size());
    }
    VS_MAKE_BUFFER(RegistrableBuffer<float2>, motion_vectors, 1)
    VS_MAKE_BUFFER(RegistrableBuffer<float>, motion_depth, 1)
    VS_MAKE_BUFFER(RegistrableBuffer<HitBSDF>, hit_bsdfs, 1)
    VS_MAKE_BUFFER(RegistrableManaged<float4>, rt_buffer, 1)
    VS_MAKE_BUFFER(RegistrableManaged<RadType4>, direct_lighting, 1)
    VS_MAKE_BUFFER(RegistrableManaged<RadType4>, indirect_lighting, 1)
    // Allocated only for a denoiser that explicitly requests lobe signals.
    VS_MAKE_BUFFER(RegistrableBuffer<float4>, denoiser_diffuse, 3)
    VS_MAKE_BUFFER(RegistrableBuffer<float4>, denoiser_specular, 3)
    VS_MAKE_BUFFER(RegistrableBuffer<float4>, denoiser_bypass, 3)
    VS_MAKE_BUFFER(RegistrableBuffer<float4>, denoiser_di_specular, 1)
    VS_MAKE_BUFFER(RegistrableBuffer<float4>, denoiser_gi_specular, 1)
    VS_MAKE_BUFFER(RegistrableBuffer<float4>, denoiser_di_bypass, 1)
    void prepare_denoiser_signals(bool required = true) noexcept {
        // Shared ReBLUR supplies its own lobe views. Keep the generic slots
        // registered so switching back can rebind the same descriptors.
        generic_signals_required_ = required;
        const uint pixels = required ? frame_buffer_size() : 1u;
        auto prepare = [&](RegistrableBuffer<float4> &buffer, uint count, const char *name) {
            if (buffer.size() != count * pixels)
                init_buffer_impl(buffer, buffer.has_registered(), name, count, pixels);
        };
        prepare(denoiser_diffuse_, 3u, "FrameBuffer::denoiser_diffuse");
        prepare(denoiser_specular_, 3u, "FrameBuffer::denoiser_specular");
        prepare(denoiser_bypass_, 3u, "FrameBuffer::denoiser_bypass");
        prepare(denoiser_di_specular_, 1u, "FrameBuffer::denoiser_di_specular");
        prepare(denoiser_gi_specular_, 1u, "FrameBuffer::denoiser_gi_specular");
        prepare(denoiser_di_bypass_, 1u, "FrameBuffer::denoiser_di_bypass");
    }
    [[nodiscard]] BufferView<float4> denoiser_layer_view(const RegistrableBuffer<float4> &buffer, uint layer) const noexcept {
        return buffer.view(layer * frame_buffer_size(), frame_buffer_size());
    }
    VS_MAKE_BUFFER(RegistrableManaged<float4>, accumulation_buffer, 1)
    VS_MAKE_BUFFER(PrimaryRayBuffer, rays, 1)
    VS_MAKE_DOUBLE_BUFFER(RegistrableBuffer<TriangleHit>, visibility_buffer)
    /// used for editor
    /// Display in full screen on the screen

    GpuTexture2D view_texture_;

    RegistrableManaged<TriangleHit> hit_buffer_;
    OC_MAKE_MEMBER_GETTER(hit_buffer, &)
    VS_MAKE_BUFFER(RegistrableBuffer<CoveragePlaneHistory>, coverage_history, 1)

#undef VS_MAKE_DOUBLE_BUFFER

#undef VS_MAKE_BUFFER

private:
    // Each view retains the geometry it actually rendered, independent of mechanics ticks.
    GpuBuffer<InstanceData> previous_instances_;
    // Per mesh: bind vertex base, palette base, bone count, previously skinned.
    Managed<uint4> previous_skinning_ranges_;
    Managed<float4x4> previous_skinning_matrices_;
    static constexpr auto motion_history_abi = " [surface-motion-history-v9-papers]";
    struct MotionSnapshot {
        std::weak_ptr<const GeometryGpuResource> geometry;
        uint64_t build{};
        uint64_t layout_revision{};
        uint64_t upload_revision{};
        uint64_t visibility_revision{};
        size_t instance_count{};
        bool has_skinning{};
    } motion_snapshot_;
    bool motion_history_valid_{};
    bool omit_physical_motion_{};
    bool generic_signals_required_{true};

    struct ScreenStorage {
        uint2 block_extent{};
        size_t bytes_per_block{};
        ocarina::GpuByteBuffer buffer;

        void allocate(Device &device, uint2 extent, const string &name) noexcept;
    };

    map<string, ScreenStorage> screen_storage_;

public:
    using Desc = FrameBufferDesc;

public:
    FrameBuffer() {
        stable_planes_.set_name(string{"FrameBuffer::stable_planes"} + motion_history_abi);
    }
    explicit FrameBuffer(const FrameBufferDesc &desc);
    ~FrameBuffer() override;
    // GpuBuffer<T> stores handles/counts/descriptors, not inline T records; this
    // guard reads the unchanged host name before moving typed GPU allocations.
    void require_stable_plane_storage_abi() const noexcept {
        OC_ERROR_IF(!stable_planes_.name().ends_with(motion_history_abi),
                    "Framebuffer motion history ABI changed; restart the engine before loading the new shaders.");
    }
    void restore(RuntimeObject *old_obj) noexcept override {
        const auto *previous = hotfix::hotfix_detail::restore_source(*this, old_obj);
        if (!previous) return;
        previous->require_stable_plane_storage_abi();
        Node::restore(old_obj);
        VS_HOTFIX_MOVE_ATTRS(cur_view_, resolution_, screen_window_, accumulation_, exposure_, datas_,
                           gbuffer_callbacks_, hit_bsdfs_,
                           stable_planes_, stable_plane_history_, stable_plane_buffers_enabled_, stable_plane_history_retained_, compact_coverage_history_, stable_raw_outputs_retained_, coverage_history_, stable_direct_, stable_indirect_, stable_radiance_, stable_dominant_,
                           motion_vectors_, motion_depth_, previous_instances_, previous_skinning_ranges_, previous_skinning_matrices_,
                           motion_snapshot_, motion_history_valid_, omit_physical_motion_, generic_signals_required_,
                           hit_buffer_, screen_buffers_,
                           denoiser_diffuse_, denoiser_specular_, denoiser_bypass_, denoiser_di_specular_, denoiser_gi_specular_, denoiser_di_bypass_,
                           view_texture_, visualizer_, window_buffer_, rt_buffer_, direct_lighting_, indirect_lighting_,
                           accumulation_buffer_, rays_, visibility_buffer_,
                           tone_mapper_,
                           /// shaders
                           compute_geom_, compute_hit_, tone_mapping_, gamma_correct_,
                           accumulate_)
        restore_owner(*previous);
        for (auto &entry : gbuffer_callbacks_) {
            if (auto callback = entry.lock()) callback->callback_owner_ = this;
        }
    }
    OC_ENCODABLE_FUNC(EncodedObject, accumulation_, tone_mapper_, exposure_)
    VS_MAKE_GUI_STATUS_FUNC(Node, tone_mapper_)
    void prepare() noexcept override;
    void prepare(bool allocate_pixel_buffers) noexcept;
    [[nodiscard]] Float4 apply_exposure(const Float4 &input) const noexcept;
    [[nodiscard]] Float4 apply_exposure(const Float &exposure,
                                        const Float4 &input) const noexcept;
    [[nodiscard]] virtual RayState custom_generate_ray(const Sensor *sensor,
                                                       const SensorSample &ss) const noexcept = 0;
    void init_hit_buffer() noexcept;
    void update_screen_window() noexcept;
    OC_MAKE_MEMBER_GETTER(screen_window, )
    OC_MAKE_MEMBER_GETTER(tone_mapper, &)
    void prepare_view_texture();
    OC_MAKE_MEMBER_GETTER(view_texture, &)
    void register_callback(const SP<GBufferCallback> &cb) noexcept;
    void deregister_callback(const SP<GBufferCallback> &cb) noexcept;
    void replace_callback(const GBufferCallback *previous, const SP<GBufferCallback> &replacement) noexcept;
    void update_runtime_object(const IObjectConstructor *constructor) noexcept override;
    bool render_UI(Widgets *widgets) noexcept override;
    void render_sub_UI(Widgets *widgets) noexcept override;
    [[nodiscard]] bool enable_accumulation() const noexcept { return accumulation_.hv(); }
    void set_enable_accumulation(bool enable) noexcept { accumulation_ = enable; }
    OC_MAKE_MEMBER_GETTER(visualizer, &)
    OC_MAKE_MEMBER_GETTER(window_buffer, &)
    void fill_window_buffer(const GpuTexture2D &input) noexcept;
    void download_final_picture(float4 *data) const noexcept;
    void resize(uint2 res) noexcept;
    virtual void update_resolution(uint2 res) noexcept;
    [[nodiscard]] uint pixel_num() const noexcept;
    OC_MAKE_MEMBER_GETTER(resolution, )
    [[nodiscard]] uint pixel_index(uint2 pos) const noexcept;
    [[nodiscard]] GpuBindlessArray &bindless_array() const noexcept;
    [[nodiscard]] const GpuBuffer<float4> &cur_screen_buffer() const noexcept;
    [[nodiscard]] virtual uint2 raytracing_resolution() const noexcept { return resolution_; }
    [[nodiscard]] virtual uint frame_buffer_size() const noexcept {
        uint2 dim = raytracing_resolution();
        return dim.x * dim.y;
    }
    void register_(const SP<ScreenBuffer> &buffer) noexcept;
    void unregister(const SP<ScreenBuffer> &buffer) noexcept;
    void unregister(const string &name) noexcept;
    void init_screen_buffer(const SP<ScreenBuffer> &buffer) noexcept;
    void prepare_screen_buffer(const SP<ScreenBuffer> &buffer) noexcept;
    // The returned view borrows storage until the framebuffer is resized or destroyed.
    [[nodiscard]] ByteBufferView prepare_screen_storage(const string &name, uint2 block_extent,
                                                        size_t bytes_per_block) noexcept;

    [[nodiscard]] GpuBindlessArray &bindless_array() noexcept;
    void after_render() noexcept;
    void manage_gbuffer_storage(bool shared_planes) noexcept;
    void prepare_motion_history() noexcept;
    [[nodiscard]] GBufferParam gbuffer_param(uint frame_index) const noexcept;
    [[nodiscard]] Float3 previous_surface_position(const Var<GBufferParam> &param, const TriangleHitVar &hit) const noexcept;
    [[nodiscard]] static Float2 compute_motion_vec(const TSensor &camera, const Float2 &p_film, const Float3 &cur_pos,
                                                   const Bool &is_hit) noexcept;

    virtual void compile() noexcept;
    void compile_compute_geom() noexcept;
    void compile_compute_hit() noexcept;
    void compile_gamma() noexcept;
    void compile_accumulation() noexcept;
    void compile_tone_mapping() noexcept;
    void update_device_data() noexcept override;
    [[nodiscard]] CommandBatch gamma_correct(const GpuTexture2D &input,
                                            const GpuTexture2D &output) const noexcept;
    [[nodiscard]] virtual CommandBatch gamma_correct() const noexcept;
    [[nodiscard]] virtual CommandBatch compute_geom(const GBufferParam &param) const noexcept;
    [[nodiscard]] virtual CommandBatch compute_GBuffer(const GBufferParam &param) const noexcept;
    [[nodiscard]] virtual CommandBatch compute_GBuffer(uint frame_index) const noexcept;
    [[nodiscard]] virtual CommandBatch compute_hit(uint frame_index, uint2 pixel) const noexcept;
    [[nodiscard]] CommandBatch accumulate(BufferView<float4> input, BufferView<float4> output,
                                         uint frame_index) const noexcept;
    [[nodiscard]] CommandBatch tone_mapping(BufferView<float4> input,
                                           const GpuTexture2D &output) const noexcept;
    /// Post-processing hook after path tracing, before accumulation/tone mapping
    /// Override in subclasses (e.g. LightFieldFrameBuffer) for custom post-processing
    [[nodiscard]] virtual CommandBatch post_path_tracing(uint frame_index) const noexcept {
        return {};
    }
    /// Check if this frame buffer requires custom post-processing pipeline
    [[nodiscard]] virtual bool has_custom_post_processing() const noexcept { return false; }
    /// Get the buffer to use for accumulation/tone_mapping after post-processing
    [[nodiscard]] virtual BufferView<float4> post_processed_buffer() const noexcept {
        return rt_buffer_.view();
    }
    /// Linear pre-tonemap source for external display bridges.
    [[nodiscard]] virtual BufferView<float4> display_source_buffer() const noexcept {
        return enable_accumulation() ? accumulation_buffer_.view() : rt_buffer_.view();
    }
    [[nodiscard]] virtual CommandBatch clear_accumulation_history() const noexcept;
    /// Final presentation stage for this frame buffer.
    /// Default: accumulate rt_buffer -> accumulation_buffer, then tone map -> output_buffer.
    /// Override in subclasses (e.g. LightFieldFrameBuffer) when the display resolution or
    /// the post-processing pipeline differs from the default framebuffer resolution().
    [[nodiscard]] virtual CommandBatch render_final(uint frame_index) const noexcept;
    Float3 add_sample(const Uint2 &pixel, Float4 val, const Uint &frame_index) noexcept;
    Float3 add_sample(const Uint2 &pixel, const Float3 &val, const Uint &frame_index) noexcept {
        return add_sample(pixel, make_float4(val, 1.f), frame_index);
    }
    template<typename T>
    void init_buffer_impl(RegistrableBuffer<T> &buffer, bool has_register, const string &desc, uint count = 1, uint pixels = 0u) noexcept {
        pixels = pixels ? pixels : frame_buffer_size();
        uint element_num = count * pixels;
        string storage_desc = desc;
        if constexpr (std::is_same_v<T, StablePlaneData>) storage_desc += motion_history_abi;
        buffer.super() = device().create_buffer<T>(element_num, storage_desc);
        vector<T> vec{};
        vec.assign(element_num, T{});
        buffer.upload_immediately(vec.data());
        buffer.set_bindless_array(bindless_array());
        buffer.register_self();
        for (int i = 1; i < count; ++i) {
            if (has_register) {
                buffer.register_view_index(i, pixels * i, pixels);
            } else {
                buffer.register_view(pixels * i, pixels);
            }
        }
    }

    template<typename T>
    void init_buffer(RegistrableBuffer<T> &buffer, const string &desc, uint count = 1) noexcept {
        init_buffer_impl(buffer, false, desc, count);
    }

    template<typename T>
    void reset_buffer(RegistrableBuffer<T> &buffer, const string &desc, uint count = 1) noexcept {
        if (buffer.size() == 0) {
            return;
        }
        init_buffer_impl(buffer, true, desc, count);
    }

    template<typename T>
    void init_buffer_impl(RegistrableManaged<T> &buffer, bool has_register, const string &desc, uint count = 1) noexcept {
        uint element_num = count * frame_buffer_size();
        buffer.reset_all(device(), element_num, desc);
        buffer.host_buffer().assign(element_num, T{});
        buffer.upload_immediately();
        buffer.set_bindless_array(bindless_array());
        buffer.register_self();
        for (int i = 1; i < count; ++i) {
            if (has_register) {
                buffer.register_view_index(i, frame_buffer_size() * i, frame_buffer_size());
            } else {
                buffer.register_view(frame_buffer_size() * i, frame_buffer_size());
            }
        }
    }

    template<typename T>
    void init_buffer(RegistrableManaged<T> &buffer, const string &desc, uint count = 1) noexcept {
        init_buffer_impl(buffer, false, desc, count);
    }

    template<typename T>
    void reset_buffer(RegistrableManaged<T> &buffer, const string &desc, uint count = 1) noexcept {
        if (buffer.device_buffer().size() == 0) {
            return;
        }
        init_buffer_impl(buffer, true, desc, count);
    }
};

}// namespace vision

