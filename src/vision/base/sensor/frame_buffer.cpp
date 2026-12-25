//
// Created by Zero on 2024/2/18.
//

#include "frame_buffer.h"
#include "base/mgr/pipeline.h"
#include "core/util/switch_profile.h"
#include <unordered_map>

namespace vision {
using namespace ocarina;

void GBufferCallback::restore_callback(const GBufferCallback &previous,
                                      const SP<GBufferCallback> &replacement) noexcept {
    if (previous.callback_owner_) {
        previous.callback_owner_->replace_callback(&previous, replacement);
    }
}

FrameBuffer::~FrameBuffer() {
    for (auto &entry : gbuffer_callbacks_) {
        if (auto callback = entry.lock(); callback && callback->callback_owner_ == this) {
            callback->callback_owner_ = nullptr;
        }
    }
}

void ScreenBuffer::update_resolution(ocarina::uint2 res, Device &device) noexcept {
    super().reset_all(device, res.x * res.y, name_);
    register_self();
}

FrameBuffer::FrameBuffer(const vision::FrameBufferDesc &desc)
    : Node(desc),
      tone_mapper_(desc.tone_mapper),
      resolution_(desc["resolution"].as_uint2(make_uint2(1280, 720))),
      screen_window_(make_float2(-1.f), make_float2(1.f)),
      exposure_(desc["exposure"].as_float(1.f)),
      accumulation_(desc["accumulation"].as_bool(true)) {
    stable_planes_.set_name(string{"FrameBuffer::stable_planes"} + motion_history_abi);
    visualizer_->init();
    update_screen_window();
    resize(resolution_);
}

void FrameBuffer::prepare() noexcept {
    prepare(true);
}

RayDataVar PrimaryRayBuffer::read(const Uint &index) const noexcept {
    if (!compact.size()) return RegistrableBuffer<RayData>::read(index);
    RayDataVar value;
    value->from_ray(compact.read(index));
    value->set_ior(1.f);
    value->set_medium(Toolkit::scene().sensor()->primary_medium());
    return value;
}

void FrameBuffer::prepare(bool allocate_pixel_buffers) noexcept {
    motion_history_valid_ = false;
    encode_data();
    datas().reset_device_buffer_immediately(device(), "FrameBuffer::encoded_data");
    datas().register_self();
    datas().upload_immediately();
    init_hit_buffer();
    if (!allocate_pixel_buffers) { return; }
    auto_manage_accumulation_buffer(accumulation_.hv());
    prepare_rt_buffer();
    if (impl_type() == "normal" && renderer().integrator()->impl_type() == "rt" &&
        scene().sensor()->impl_type() == "thin_lens") {
        // Sensor::generate_ray fixes IOR and medium per view. Ray retains
        // both per-pixel clip distances in its two full-precision float4s.
        static_assert(sizeof(Ray) == 32u);
        init_buffer(rays_.compact, "FrameBuffer::primary_rays");
        // GBufferParam still carries a valid legacy descriptor.
        rays_.super() = device().create_buffer<RayData>(1u, "FrameBuffer::unused_ray");
    } else {
        if (rays_.compact.size()) {
            bindless_array().set_buffer(rays_.compact.index().hv(), ByteBufferView{});
            rays_.compact.super().reset();
        }
        prepare_rays();
    }
    prepare_motion_depth();
}

void FrameBuffer::init_hit_buffer() noexcept {
    hit_buffer_.reset_all(device(), 1, "FrameBuffer::hit_buffer");
}

void FrameBuffer::prepare_view_texture() {
    view_texture_ = device().create_texture2d(resolution().xy(), PixelStorage::FLOAT4,
                                              "FrameBuffer::view_texture_");
}

void FrameBuffer::update_runtime_object(const vision::IObjectConstructor *constructor) noexcept {
    std::tuple tp = {addressof(visualizer_), addressof(tone_mapper_.impl())};
    HotfixSystem::replace_objects(constructor, tp);
}

bool FrameBuffer::render_UI(Widgets *widgets) noexcept {
    bool ret = widgets->use_folding_header(
        ocarina::format("{} FrameBuffer", impl_type().data()),
        [&] {
            render_sub_UI(widgets);
        });
    ret |= visualizer_->render_UI(widgets);
    return ret;
}

void FrameBuffer::render_sub_UI(Widgets *widgets) noexcept {
    auto show_buffer = [&](Managed<float4> &buffer) {
        if (buffer.device_buffer().size() == 0) {
            return;
        }
        if (widgets->radio_button(buffer.name(), cur_view_ == buffer.name())) {
            cur_view_ = buffer.name();
        }
    };
    changed_ |= widgets->drag_float("exposure", &exposure_.hv(), 0.01f, 0.f, 10.f);
    auto addr = reinterpret_cast<bool *>(&accumulation_.hv());
    changed_ |= widgets->check_box("accumulation", addr);
    if (rt_buffer_.device_buffer().size() != 0u) {
        auto_manage_accumulation_buffer(accumulation_.hv());
    }
    tone_mapper_->render_UI(widgets);
    for (auto iter = screen_buffers_.begin();
         iter != screen_buffers_.end(); ++iter) {
        show_buffer(*iter->second);
    }
}

Float4 FrameBuffer::apply_exposure(const Float &exposure, const Float4 &input) const noexcept {
    return 1.f - exp(-input * exposure);
}

void FrameBuffer::register_callback(const SP<vision::GBufferCallback> &cb) noexcept {
    if (!cb) return;
    for (const auto &entry : gbuffer_callbacks_) {
        if (entry.lock() == cb) return;
    }
    gbuffer_callbacks_.push_back(cb);
    cb->callback_owner_ = this;
}

void FrameBuffer::deregister_callback(const SP<vision::GBufferCallback> &cb) noexcept {
    auto iter = std::find_if(gbuffer_callbacks_.begin(), gbuffer_callbacks_.end(), [&](const weak_ptr<GBufferCallback> &elm) {
        return elm.lock().get() == cb.get();
    });
    if (iter != gbuffer_callbacks_.cend()) {
        gbuffer_callbacks_.erase(iter);
        if (cb->callback_owner_ == this) cb->callback_owner_ = nullptr;
    }
}

void FrameBuffer::replace_callback(const GBufferCallback *previous,
                                   const SP<GBufferCallback> &replacement) noexcept {
    for (auto &entry : gbuffer_callbacks_) {
        if (auto callback = entry.lock(); callback.get() == previous) {
            callback->callback_owner_ = nullptr;
            entry = replacement;
            replacement->callback_owner_ = this;
            return;
        }
    }
}

Float4 FrameBuffer::apply_exposure(const Float4 &input) const noexcept {
    return apply_exposure(*exposure_, input);
}

void FrameBuffer::update_screen_window() noexcept {
    float ratio = resolution_.x * 1.f / resolution_.y;
    if (ratio > 1.f) {
        screen_window_.lower = make_float2(-ratio, -1.f);
        screen_window_.upper = make_float2(ratio, 1.f);
    } else {
        screen_window_.lower = make_float2(-1.f, -1.f / ratio);
        screen_window_.upper = make_float2(1.f, 1.f / ratio);
    }
}

void FrameBuffer::init_screen_buffer(const SP<ScreenBuffer> &buffer) noexcept {
    buffer->reset_all(device(), pixel_num(), buffer->name());
    vector<float4> vec{};
    vec.assign(pixel_num(), float4{});
    buffer->set_bindless_array(bindless_array());
    buffer->register_self();
}

void FrameBuffer::prepare_screen_buffer(const SP<vision::ScreenBuffer> &buffer) noexcept {
    ocarina::switch_profile::Scope profile{"FrameBuffer::prepare_screen_buffer", "buffers"};
    init_screen_buffer(buffer);
    register_(buffer);
}

void FrameBuffer::compile_accumulation() noexcept {
    ocarina::switch_profile::Scope profile{"RGBFilm-accumulation.compile", "compile"};
    Kernel kernel = [&](BufferVar<float4> input, BufferVar<float4> output, Uint frame_index) {
        Float4 accum_prev = output.read(dispatch_id());
        Float4 val = input.read(dispatch_id());
        Float a = 1.f / (frame_index + 1);
        val = lerp(make_float4(a), accum_prev, val);
        output.write(dispatch_id(), val);
    };
    accumulate_ = device().compile(kernel, "RGBFilm-accumulation");
}

void FrameBuffer::update_device_data() noexcept {
    if (has_changed()) {
        update_data();
        EncodedObject::upload_immediately();
    }
}

void FrameBuffer::compile_tone_mapping() noexcept {
    ocarina::switch_profile::Scope profile{"RGBFilm-tone_mapping-tex.compile", "compile"};
    Kernel kernel_tex = [&](BufferVar<float4> input, Texture2DVar output, Float exposure) {
        Float4 val = input.read(dispatch_id());
        val = apply_exposure(exposure, val);
        val = tone_mapper_->apply(val);
        val.w = 1.f;
        output.write(dispatch_idx().xy(), val);
    };
    tone_mapping_ = device().compile(kernel_tex, "RGBFilm-tone_mapping-tex");
}

void FrameBuffer::compile_gamma() noexcept {
    ocarina::switch_profile::Scope profile{"FrameBuffer-gamma_correction-tex.compile", "compile"};
    Kernel kernel_tex = [&](Texture2DVar input, Texture2DVar output) {
        Float4 val = input.read<float4>(dispatch_idx().xy());
        val = linear_to_srgb(val);
        val.w = 1.f;
        output.write(dispatch_idx().xy(), val);
    };
    gamma_correct_ = device().compile(kernel_tex, "FrameBuffer-gamma_correction-tex");
}

namespace {
Float3 previous_skinning_position(const Var<GBufferParam> &param, const Uint4 &range, const Uint &vertex) {
    auto input = param.skinning_vertices.read(range.x + vertex);
    Float3 position = input.bind_position.xyz();
    $if(range.w != 0u) {
        // Blend the affine columns in the same order as the current-pose SkinKernel.
        Float3 x = make_float3(0.f), y = make_float3(0.f), z = make_float3(0.f), t = make_float3(0.f);
        Float total = 0.f;
        for (uint i = 0; i < 4; ++i) {
            Uint id = input.bone_ids[i];
            Float weight = input.bone_weights[i];
            $if((id < range.z) && (weight > 0.f)) {
                auto m = param.previous_skinning_matrices.read(range.y + id);
                x += weight * m[0].xyz();
                y += weight * m[1].xyz();
                z += weight * m[2].xyz();
                t += weight * m[3].xyz();
                total += weight;
            };
        }
        $if(total > 0.f) {
            position = (x * position.x + y * position.y + z * position.z + t) / total;
        };
    };
    return position;
}
}// namespace

Float3 FrameBuffer::previous_surface_position(const Var<GBufferParam> &param, const TriangleHitVar &hit) const noexcept {
    auto &geometry = pipeline()->geometry();
    auto instance = param.previous_instances.read(hit.inst_id);
    auto mesh = geometry.data()->mesh_handles().read(instance.mesh_id);
    auto tri = geometry.get_triangle(mesh.triangle_buffer, hit.prim_id);
    Uint4 range = param.previous_skinning_ranges.read(instance.mesh_id);
    Float3 local;
    $if(range.x != InvalidUI32) {
        auto a = previous_skinning_position(param, range, tri.i);
        auto b = previous_skinning_position(param, range, tri.j);
        auto c = previous_skinning_position(param, range, tri.k);
        local = hit->triangle_lerp(a, b, c);
    } $else {
        auto [v0, v1, v2] = geometry.get_vertices(mesh.vertex_buffer, tri);
        local = hit->triangle_lerp(v0->position(), v1->position(), v2->position());
    };
    return transform_point(instance->o2w(), local);
}

void FrameBuffer::compile_compute_geom() noexcept {
    TSensor &camera = scene().sensor();
    TSampler &sampler = renderer().sampler();
    TLightSampler &light_sampler = renderer().light_sampler();
    const bool write_guides = impl_type() == "normal";
    Kernel kernel = [&](Var<GBufferParam> param, BufferVar<float4> guides) {
        auto &frame_index = param.frame_index;
        auto &vbuffer = param.visibility_buffer;
        auto &motion_vectors = param.motion_vectors;
        auto &rays = param.rays;
        // RenderEnv samples wavelengths while recording this kernel.
        sampler->load_data();
        RenderEnv render_env;
        render_env.initial(sampler, frame_index, spectrum());
        Uint2 pixel = dispatch_idx().xy();
        sampler->set_seed(pixel, frame_index, Dimension::Camera);
        camera->load_data();

        SensorSample ss = sampler->sensor_sample(pixel, camera->filter(), param.camera_jitter != 0u);
        if (write_guides) {
            // The 4x4 resampler looks up a single offset for the footprint.
            // Keep a coherent lattice across pixels and visit all four HR
            // phases. Respect integrators that require center primary rays.
            Float dx = select((frame_index & 1u) != 0u, 0.25f, -0.25f);
            Float dy = select(((frame_index ^ (frame_index >> 1u)) & 1u) != 0u, -0.25f, 0.25f);
            ss.p_film = make_float2(pixel) + make_float2(0.5f) +
                        select(param.camera_jitter != 0u, make_float2(dx,dy), make_float2(0.f));
            ss.filter_weight = 1.f;
        }

        sampler->set_seed(pixel, frame_index, 0);

        RayState rs = custom_generate_ray(camera.get(), ss);
        TriangleHitVar hit = pipeline()->geometry().trace_closest(rs.ray);
        if (rays_.compact.size()) {
            rays_.compact.write(dispatch_id(), rs.ray);
        } else {
            RayDataVar ray_data;
            ray_data->from_ray_state(rs);
            rays.write(dispatch_id(), ray_data);
        }

        // Write hit to visibility buffer
        vbuffer.write(dispatch_id(), hit);

        // Shared ReBLUR derives motion from the GI prefix. Specialize here
        // while recording the kernel, keeping the full path unchanged.
        if (omit_physical_motion_ && !write_guides) return;

        Float2 motion_vec = make_float2(0.f);
        Float depth_motion = 0.f;
        Float distance = 0.f;

        $if(hit->is_hit()) {
            Interaction it = pipeline()->geometry().compute_surface_interaction(hit, rs.ray, true);
            if (write_guides) distance = length(it.pos - rs.ray->origin());
            for (auto &cb : gbuffer_callbacks_) {
                cb.lock()->compute_GBuffer(rs, it);
            }
            $if(param.motion_history_valid != 0u) {
                Float3 previous_position = previous_surface_position(param, hit);
                motion_vec = compute_motion_vec(camera, ss.p_film, previous_position, true);
                depth_motion = camera->prev_linear_depth(previous_position) - camera->linear_depth(it.pos);
            };
        };
        if (!omit_physical_motion_) {
            motion_vectors.write(dispatch_id(), motion_vec);
            param.motion_depth.write(dispatch_id(), depth_motion);
        }
        if (write_guides) {
            // Preserve the denoiser's own motion/depth-difference buffers.
            // Sky rotation uses the previous eye, so translation contributes zero.
            Float2 mv = motion_vec;
            $if(hit->is_miss() && param.motion_history_valid != 0u) {
                Float3 far_point = camera->prev_device_position() + 10000.f * rs.ray->direction();
                $if(camera->prev_linear_depth(far_point) > 0.f) {
                    mv = ss.p_film - camera->prev_raster_coord(far_point).xy();
                };
            };
            Float2 phase = clamp(ss.p_film - make_float2(pixel), 0.f, 1.f);
            Float2 bits = floor(phase * 2047.f + 0.5f);
            Float packed = select(param.camera_jitter != 0u, 1.f + bits.x + 2048.f * bits.y, 0.f);
            guides.write(dispatch_id(), make_float4(mv, packed, distance));
        }
    };
    compute_geom_ = device().compile(kernel, "rt_geom");
    compute_geom_.prewarm_compute();
}

void FrameBuffer::compile_compute_hit() noexcept {
    TSensor &camera = scene().sensor();
    TSampler &sampler = renderer().sampler();
    Kernel kernel = [&](BufferVar<TriangleHit> hit_buffer, Uint2 pixel, Uint frame_index) {
        camera->load_data();
        sampler->load_data();
        sampler->set_seed(pixel, frame_index, 0);
        SensorSample ss = sampler->sensor_sample(pixel, camera->filter());
        RayState rs = camera->generate_ray(ss);
        TriangleHitVar hit = pipeline()->geometry().trace_closest(rs.ray);
        hit_buffer.write(0, hit);
    };
    compute_hit_ = device().compile(kernel, "FrameBuffer_compute_hit_");
}

void FrameBuffer::compile() noexcept {
    compile_gamma();
    compile_compute_geom();
    compile_compute_hit();
    compile_accumulation();
    compile_tone_mapping();
}

CommandBatch FrameBuffer::compute_hit(uint frame_index, uint2 pixel) const noexcept {
    CommandBatch ret;
    ret << compute_hit_(hit_buffer_, pixel, frame_index).dispatch(1);
    return ret;
}

CommandBatch FrameBuffer::compute_geom(const vision::GBufferParam &param) const noexcept {
    CommandBatch ret;
    const auto storage = screen_storage_.find(motion_guides);
    const auto guides = storage == screen_storage_.end()
        ? rt_buffer().descriptor() : storage->second.buffer.view_as<float4>().descriptor();
    ret << compute_geom_(param, guides).dispatch(resolution());
    return ret;
}

CommandBatch FrameBuffer::compute_GBuffer(const GBufferParam &param) const noexcept {
    CommandBatch ret;
    ret << compute_geom(param);
    return ret;
}

GBufferParam FrameBuffer::gbuffer_param(uint frame_index) const noexcept {
    GBufferParam param;

    auto vbuffer = cur_visibility_buffer_view(frame_index).descriptor();

    param.frame_index = frame_index;
    param.camera_jitter = renderer().integrator()->jitter_primary_samples();
    param.visibility_buffer = vbuffer;
    param.motion_vectors = motion_vectors().descriptor();
    param.rays = rays().descriptor();
    param.previous_instances = previous_instances_.descriptor();
    param.skinning_vertices = pipeline()->geometry().data()->skinning_vertices().descriptor();
    param.previous_skinning_ranges = previous_skinning_ranges_.device_buffer().descriptor();
    param.previous_skinning_matrices = previous_skinning_matrices_.device_buffer().descriptor();
    param.motion_depth = motion_depth().descriptor();
    param.motion_history_valid = motion_history_valid_;

    return param;
}

CommandBatch FrameBuffer::compute_GBuffer(uint frame_index) const noexcept {
    return compute_GBuffer(gbuffer_param(frame_index));
}

CommandBatch FrameBuffer::gamma_correct(const ocarina::GpuTexture2D &input,
                                       const ocarina::GpuTexture2D &output) const noexcept {
    CommandBatch ret;
    ret << gamma_correct_(input,
                              output)
               .dispatch(resolution());
    return ret;
}

CommandBatch FrameBuffer::accumulate(BufferView<float4> input, BufferView<float4> output,
                                    uint frame_index) const noexcept {
    CommandBatch ret;
    ret << accumulate_(input,
                       output,
                       frame_index)
               .dispatch(resolution());
    return ret;
}

CommandBatch FrameBuffer::tone_mapping(BufferView<ocarina::float4> input, const ocarina::GpuTexture2D &output) const noexcept {
    CommandBatch ret;
    ret << tone_mapping_(input,
                             output, exposure_.hv())
               .dispatch(resolution());
    return ret;
}

CommandBatch FrameBuffer::render_final(uint frame_index) const noexcept {
    CommandBatch ret;
    if (accumulation_.hv()) {
        ret << accumulate(rt_buffer_.view(), accumulation_buffer_.view(), frame_index);
    }
    if (!pipeline()->linear_display_only()) {
        ret << tone_mapping(display_source_buffer(), view_texture_);
    }
    return ret;
}

CommandBatch FrameBuffer::clear_accumulation_history() const noexcept {
    CommandBatch ret;
    if (accumulation_buffer_.device_buffer().size() != 0) {
        ret << pipeline()->reset_buffer(accumulation_buffer_.view(), make_float4(0.f),
                                        "FrameBuffer_clear_accumulation_history");
    }
    return ret;
}

CommandBatch FrameBuffer::gamma_correct() const noexcept {
    return gamma_correct(view_texture_, view_texture_);
}

Float3 FrameBuffer::add_sample(const Uint2 &pixel, Float4 val, const Uint &frame_index) noexcept {
    Uint index = dispatch_id(pixel);
    val = Env::instance().zero_if_nan_inf(val);
    rt_buffer_.write(index, val);
    return val.xyz();
}

void FrameBuffer::register_(const SP<ScreenBuffer> &buffer) noexcept {
    auto iter = screen_buffers_.find(buffer->name());
    if (iter != screen_buffers_.end()) {
        OC_ERROR("");
    }
    screen_buffers_.insert(std::make_pair(buffer->name(), buffer));
}

void FrameBuffer::unregister(const SP<ScreenBuffer> &buffer) noexcept {
    unregister(buffer->name());
}

void FrameBuffer::unregister(const std::string &name) noexcept {
    auto iter = screen_buffers_.find(name);
    if (iter == screen_buffers_.end()) {
        OC_ERROR("");
    }
    if (cur_view_ == name) cur_view_ = final_result;
    screen_buffers_.erase(iter);
}

GpuBindlessArray &FrameBuffer::bindless_array() const noexcept {
    return pipeline()->bindless_array();
}

uint FrameBuffer::pixel_index(uint2 pos) const noexcept {
    return pos.y * resolution().x + pos.x;
}

void FrameBuffer::fill_window_buffer(const GpuTexture2D &input) noexcept {
    input.download_immediately(window_buffer_.data());
    visualizer_->draw(window_buffer_.data());
}

void FrameBuffer::download_final_picture(float4 *data) const noexcept {
    view_texture_.download_immediately(data);
}

void FrameBuffer::resize(ocarina::uint2 res) noexcept {
    window_buffer_.resize(res.x * res.y, make_float4(0.f));
    resolution_ = res;
}

void FrameBuffer::manage_gbuffer_storage(bool shared_planes) noexcept {
    // Callbacks run inside the hit path. Skinned views also expose physical
    // motion for readback. GI still needs the previous transforms in all modes.
    const bool single_visibility = shared_planes && gbuffer_callbacks_.empty();
    const bool omit_motion = single_visibility && !motion_snapshot_.has_skinning;
    const uint pixels = frame_buffer_size();
    const uint motion_pixels = omit_motion ? 1u : pixels;
    const uint frames = single_visibility ? 1u : 2u;
    const bool resize_visibility = visibility_buffer_.size() != frames * pixels;
    const bool motion_changed = omit_physical_motion_ != omit_motion;
    if (!resize_visibility && !motion_changed && motion_vectors_.size() == motion_pixels &&
        motion_depth_.size() == motion_pixels) return;

    const bool compiled = compute_geom_.has_function();
    if (compiled) pipeline()->stream() << synchronize() << commit();
    if (resize_visibility) {
        const bool registered = visibility_buffer_.has_registered();
        init_buffer_impl(visibility_buffer_, registered, "FrameBuffer::visibility_buffer", frames, pixels);
        // Keep both bindless indices for cached kernels. Only the current hit
        // is consumed in shared mode, whichever parity this frame selects.
        if (single_visibility) {
            if (registered) visibility_buffer_.register_view_index(1u, 0u, pixels);
            else visibility_buffer_.register_view(0u, pixels);
        }
    }
    if (motion_vectors_.size() != motion_pixels)
        init_buffer_impl(motion_vectors_, motion_vectors_.has_registered(), "FrameBuffer::motion_vectors", 1u, motion_pixels);
    if (motion_depth_.size() != motion_pixels)
        init_buffer_impl(motion_depth_, motion_depth_.has_registered(), "FrameBuffer::motion_depth", 1u, motion_pixels);
    omit_physical_motion_ = omit_motion;
    if (compiled) {
        pipeline()->upload_bindless_array();
        if (motion_changed) {
            Global::SceneGpuContextScope scene_gpu_context{
                scene().geometry().bindless_array(), scene().geometry().gpu_resource()->device()};
            compile_compute_geom();
        }
    }
}

void FrameBuffer::manage_stable_plane_buffers(bool enabled, bool retain_history, bool compact_coverage_history, bool retain_raw_outputs) noexcept {
    stable_plane_buffers_enabled_ = enabled;
    stable_plane_history_retained_ = retain_history;
    compact_coverage_history_ = compact_coverage_history;
    stable_raw_outputs_retained_ = retain_raw_outputs;
    uint pixels = enabled ? frame_buffer_size() : 1u;
    uint history_pixels = enabled && retain_history && !compact_coverage_history ? frame_buffer_size() : 1u;
    uint coverage_pixels = enabled && retain_history && compact_coverage_history ? frame_buffer_size() : 1u;
    uint raw_pixels = enabled && retain_raw_outputs ? frame_buffer_size() : 1u;
    auto resize = [&]<typename T>(RegistrableBuffer<T> &buffer, uint count, uint view_pixels, const char *name) {
        if (buffer.size() == count * view_pixels) { return; }
        init_buffer_impl(buffer, buffer.has_registered(), name, count, view_pixels);
    };
    resize(stable_planes_, StablePlaneCount, pixels, "FrameBuffer::stable_planes");
    // Release unconsumed raw channels before allocating a new history mode.
    if (!retain_raw_outputs) {
        resize(stable_direct_, StablePlaneCount, raw_pixels, "FrameBuffer::stable_direct");
        resize(stable_indirect_, StablePlaneCount, raw_pixels, "FrameBuffer::stable_indirect");
    }
    // Release the inactive representation before allocating the larger active
    // image, avoiding a transient full+compact history working set on switches.
    if (compact_coverage_history) {
        resize(stable_plane_history_, StablePlaneCount, history_pixels, "FrameBuffer::stable_plane_history");
        resize(coverage_history_, 1u, coverage_pixels, "FrameBuffer::coverage_history");
    } else {
        resize(coverage_history_, 1u, coverage_pixels, "FrameBuffer::coverage_history");
        resize(stable_plane_history_, StablePlaneCount, history_pixels, "FrameBuffer::stable_plane_history");
    }
    if (retain_raw_outputs) {
        resize(stable_direct_, StablePlaneCount, raw_pixels, "FrameBuffer::stable_direct");
        resize(stable_indirect_, StablePlaneCount, raw_pixels, "FrameBuffer::stable_indirect");
    }
    resize(stable_radiance_, 1u, pixels, "FrameBuffer::stable_radiance");
    resize(stable_dominant_, 1u, pixels, "FrameBuffer::stable_dominant");
}

void FrameBuffer::ScreenStorage::allocate(Device &device, uint2 extent, const string &name) noexcept {
    const size_t blocks_x = (size_t(extent.x) + block_extent.x - 1u) / block_extent.x;
    const size_t blocks_y = (size_t(extent.y) + block_extent.y - 1u) / block_extent.y;
    buffer = device.create_byte_buffer(blocks_x * blocks_y * bytes_per_block, name);
}

ByteBufferView FrameBuffer::prepare_screen_storage(const string &name, uint2 block_extent,
                                                   size_t bytes_per_block) noexcept {
    OC_ERROR_IF(block_extent.x == 0u || block_extent.y == 0u || bytes_per_block == 0u,
                "Invalid screen storage layout for {}", name);
    auto [it, inserted] = screen_storage_.try_emplace(name);
    auto &storage = it->second;
    if (inserted) {
        storage.block_extent = block_extent;
        storage.bytes_per_block = bytes_per_block;
        storage.allocate(device(), resolution(), name);
    } else {
        OC_ERROR_IF(any(storage.block_extent != block_extent) || storage.bytes_per_block != bytes_per_block,
                    "Screen storage layout changed for {}", name);
    }
    return storage.buffer.view();
}

void FrameBuffer::update_resolution(ocarina::uint2 res) noexcept {
    OC_INFO_FORMAT("FrameBuffer::update_resolution input=({}, {}), prev=({}, {}), rt_before=({}, {})",
                   res.x, res.y, resolution_.x, resolution_.y,
                   raytracing_resolution().x, raytracing_resolution().y);
    // Light-field views may already report the new ray count. The existing
    // ray allocation still identifies the size of one previous view.
    const bool single_visibility = visibility_buffer_.size() != 0u && visibility_buffer_.size() == rays_.size();
    resize(res);
    if (stable_planes_.has_registered()) {
        manage_stable_plane_buffers(stable_plane_buffers_enabled_, stable_plane_history_retained_, compact_coverage_history_, stable_raw_outputs_retained_);
    }
    if (!omit_physical_motion_) {
        reset_motion_vectors();
        reset_motion_depth();
    }
    motion_history_valid_ = false;
    reset_hit_bsdfs();
    reset_rt_buffer();
    reset_direct_lighting();
    reset_indirect_lighting();
    if (denoiser_diffuse_.has_registered()) prepare_denoiser_signals(generic_signals_required_);
    reset_accumulation_buffer();
    if (rays_.compact.size()) reset_buffer(rays_.compact, "FrameBuffer::primary_rays");
    else reset_rays();
    if (single_visibility) manage_gbuffer_storage(true);
    else reset_visibility_buffer();
    for (auto &entry : screen_storage_) {
        entry.second.buffer.reset();
    }
    for (auto &[name, storage] : screen_storage_) {
        storage.allocate(device(), res, name);
    }
    update_screen_window();
    // Data-only embedded bases have no pixel storage until their first render.
    if (rt_buffer_.device_buffer().size() != 0u) {
        auto_manage_accumulation_buffer(accumulation_.hv());
    }
    for (auto &it : screen_buffers_) {
        it.second->update_resolution(res, device());
    }
    OC_INFO_FORMAT("FrameBuffer::update_resolution done resolution=({}, {}), rt_after=({}, {}), pixel_num={}",
                   resolution_.x, resolution_.y,
                   raytracing_resolution().x, raytracing_resolution().y,
                   pixel_num());
}

uint FrameBuffer::pixel_num() const noexcept {
    return resolution_.x * resolution_.y;
}

GpuBindlessArray &FrameBuffer::bindless_array() noexcept {
    return pipeline()->bindless_array();
}

void FrameBuffer::prepare_motion_history() noexcept {
    // GBuffer overwrites every pixel. Reuse the allocation made by prepare()
    // or update_resolution(), including when invalidating geometry history.
    auto_manage_motion_depth(true);
    if (impl_type() == "normal") {
        (void)prepare_screen_storage(motion_guides, make_uint2(1u), sizeof(float4));
    }
    auto resource = pipeline()->geometry().gpu_resource();
    auto &data = resource->data();
    auto &snapshot = motion_snapshot_;
    // Allocators can reuse a retired scene's address and build count. A weak
    // reference distinguishes the owners without keeping old GPU scenes alive.
    if (snapshot.geometry.lock() == resource && snapshot.build == resource->build_count() &&
        snapshot.layout_revision == data.instance_layout_revision() &&
        snapshot.instance_count == data.instances().size()) return;
    // Rebuilt/replaced geometry may reuse instance/primitive indices for different
    // surfaces. Discard the denoiser history as well as the geometric snapshot.
    if (previous_instances_.size() != 0) pipeline()->invalidate();
    motion_history_valid_ = false;
    snapshot.geometry = resource;
    snapshot.build = resource->build_count();
    snapshot.layout_revision = data.instance_layout_revision();
    snapshot.instance_count = data.instances().size();
    std::unordered_map<const SkinningPalette *, uint> bases;
    vector<uint4> ranges;
    uint count = 0u;
    data.for_each_mesh([&](const Mesh *mesh, uint i) {
        const auto *palette = mesh->skinning_palette().get();
        if (!palette) {
            ranges.push_back(make_uint4(InvalidUI32, 0u, 0u, 0u));
            return;
        }
        const auto [base, inserted] = bases.try_emplace(palette, count);
        const auto bones = palette->matrices.size();
        if (inserted) {
            OC_ERROR_IF(bones == 0 || bones > InvalidUI32 - count, "Invalid skinning matrix range");
            count += static_cast<uint>(bones);
        }
        ranges.push_back(make_uint4(data.skinning_vertex_offsets().at(i), base->second, static_cast<uint>(bones), 0u));
    });
    snapshot.has_skinning = count != 0u;
    if (ranges.empty()) ranges.push_back(make_uint4(InvalidUI32, 0u, 0u, 0u));
    previous_skinning_ranges_.set_host(std::move(ranges));
    previous_skinning_ranges_.reset_device_buffer_immediately(device(), "Motion skinning ranges");
    previous_skinning_ranges_.upload_immediately();
    previous_skinning_matrices_.reset_all(device(), std::max(1u, count), "Previous skinning matrices");
    previous_instances_ = device().create_buffer<InstanceData>(
        std::max(size_t{1}, snapshot.instance_count), "Previous instance transforms");
}

void FrameBuffer::after_render() noexcept {
    auto resource = pipeline()->geometry().gpu_resource();
    auto &data = resource->data();
    auto &snapshot = motion_snapshot_;
    // Each view keeps its own completed copy. Reusing that copy (never aliasing
    // the live instances) preserves the old transforms across an in-place upload.
    // Palettes can change independently of instance uploads, even in bind pose.
    if (motion_history_valid_ && !snapshot.has_skinning &&
        snapshot.upload_revision == data.instance_upload_revision() &&
        snapshot.visibility_revision == resource->visibility_revision()) return;
    auto &stream = pipeline()->stream();
    if (!data.instances().empty())
        stream << previous_instances_.view().copy_from(data.instances().device_buffer().view());
    bool ranges_changed = false;
    uint next = 0;
    data.for_each_mesh([&](const Mesh *mesh, uint i) {
        const auto *palette = mesh->skinning_palette().get();
        if (!palette) return;
        auto &range = previous_skinning_ranges_[i];
        const uint active = mesh->deformed_bounds().has_value();
        ranges_changed |= range.w != active;
        range.w = active;
        // Ranges are assigned in first-use order. Other meshes may share this pose.
        if (range.y == next) {
            std::copy(palette->matrices.begin(), palette->matrices.end(),
                      previous_skinning_matrices_.host_buffer().begin() + next);
            next += range.z;
        }
    });
    if (ranges_changed) stream << previous_skinning_ranges_.upload();
    if (next) stream << previous_skinning_matrices_.upload();
    stream << synchronize() << commit();
    snapshot.upload_revision = data.instance_upload_revision();
    snapshot.visibility_revision = resource->visibility_revision();
    motion_history_valid_ = true;
}

const GpuBuffer<float4> &FrameBuffer::cur_screen_buffer() const noexcept {
    return screen_buffers_.at(cur_view_)->device_buffer();
}

Float2 FrameBuffer::compute_motion_vec(const TSensor &camera, const Float2 &p_film,
                                       const Float3 &cur_pos, const Bool &is_hit) noexcept {
    Float2 ret = make_float2(0.f);
    $if(is_hit) {
        Float2 raster_coord = camera->prev_raster_coord(cur_pos).xy();
        ret = p_film - raster_coord;
    };
    return ret;
}

}// namespace vision
