//
// Created by Zero on 04/09/2022.
//

#include "pipeline.h"
#include "core/util/switch_profile.h"
#include "interactive_runtime_switches.h"
#include "base/sensor/photosensory.h"
#include "base/color/spectrum.h"
#include <memory>

namespace vision {
using namespace ocarina;

namespace {

[[nodiscard]] bool output_requires_gamma(const OutputDesc &desc) noexcept {
    return !(desc.fn.ends_with("exr") || desc.fn.ends_with("hdr"));
}

}// namespace

Pipeline::Pipeline(const vision::PipelineDesc &desc)
    : Node(desc),
      device_(&Global::instance().device()),
      stream_(device().create_stream()),
      bindless_array_(device().create_bindless_array()) {}

void Pipeline::initialize_(const vision::NodeDesc &node_desc) noexcept {
    const Desc &desc = static_cast<const Desc &>(node_desc);
    Global::instance().set_pipeline(shared_from_this());
    frame_buffer_desc_ = desc.frame_buffer_desc;
    ocarina::gpu::initialize_diagnostics();
    Env::set_code_obfuscation(desc["obfuscation"].as_bool(false));
    Env::set_valid_check(desc["valid_check"].as_bool(false));
    renderer_.set_frame_buffer(Node::create_shared<FrameBuffer>(desc.frame_buffer_desc));
}

void Pipeline::activate_global_context() noexcept {
    try {
        Global::instance().set_pipeline(shared_from_this());
    } catch (const std::bad_weak_ptr &) {
    }
}

bool Pipeline::create_view_context(uint64_t view_id, uint2 resolution, string_view denoiser_type) noexcept {
    ocarina::switch_profile::Scope profile{"view.create_context", "view"};
    activate_global_context();
    if (view_id == 0u || view_contexts_.contains(view_id)) {
        return view_id != 0u;
    }

    try {
        auto context = make_unique<ViewContext>();
        context->renderer.set_frame_buffer(Node::create_shared<FrameBuffer>(frame_buffer_desc_));
        auto [it, inserted] = view_contexts_.emplace(view_id, std::move(context));
        if (!inserted || !activate_view_context(view_id)) {
            return false;
        }

        auto view_desc = renderer_desc_;
        if (!denoiser_type.empty()) {
            view_desc.integrator_desc.denoiser_desc = DenoiserDesc{string(denoiser_type)};
        }
        renderer().pre_init(view_desc);
        renderer().init(view_desc, scene_view_);
        scene_view_.sensor().init(sensor_desc_);
        frame_buffer()->update_resolution(resolution);
        frame_buffer()->prepare();
        scene_view_.sensor()->prepare();
        scene_view_.sensor()->update_resolution(resolution);
        scene_view_.sensor()->update_device_data();
        // Enable the denoiser BEFORE renderer().prepare(): PathTracingIntegrator::prepare()
        // only allocates the denoiser's buffers (and registers its GBuffer callback) when
        // the denoiser is enabled. Syncing after prepare() left a denoise-enabled view
    // context with an unprepared denoiser -> unallocated denoiser buffers -> GPU crash on
        // the first dispatch. compile() still follows prepare() (canonical order).
        sync_output_denoise();
        OC_INFO_FORMAT("Pipeline::create_view_context synced output denoise: view={} denoise={}",
                       view_id, output_desc_.denoise);
        renderer().prepare(scene_view_);
        upload_scene_bindless_array();
        sync_output_denoise();
        compile();
        upload_bindless_array();
        invalidate();
        return true;
    } catch (...) {
        activate_view_context(0u);
        view_contexts_.erase(view_id);
        return false;
    }
}

bool Pipeline::activate_view_context(uint64_t view_id) noexcept {
    if (view_id == 0u) {
        active_renderer_ = &renderer_;
        scene_view_.set_sensor_override(nullptr);
        return true;
    }
    auto it = view_contexts_.find(view_id);
    if (it == view_contexts_.end()) {
        return false;
    }
    active_renderer_ = &it->second->renderer;
    scene_view_.set_sensor_override(&it->second->sensor);
    return true;
}

void Pipeline::remove_view_context(uint64_t view_id) noexcept {
    if (view_id == 0u) return;
    activate_view_context(0u);
    view_contexts_.erase(view_id);
}

void Pipeline::clear_view_contexts() noexcept {
    activate_view_context(0u);
    view_contexts_.clear();
}

void Pipeline::invalidate_view_context(uint64_t view_id) noexcept {
    if (activate_view_context(view_id)) {
        invalidate();
    }
}

void Pipeline::invalidate_all_view_contexts() noexcept {
    for (const auto &[view_id, context] : view_contexts_) {
        (void)context;
        invalidate_view_context(view_id);
    }
    activate_view_context(0u);
}

void Pipeline::invalidate_dynamic_geometry() noexcept {
    auto *previous_renderer = active_renderer_;
    auto *previous_sensor = scene_view_.sensor_override_;
    auto invalidate_if_needed = [&] {
        // PT and ReSTIR reproject rigid and skinned surfaces. Topology changes
        // still invalidate the per-view history in prepare_motion_history().
        const auto type = integrator()->impl_type();
        if (frame_buffer()->enable_accumulation() || (type != "pt" && type != "rt")) invalidate();
    };
    activate_view_context(0u);
    invalidate_if_needed();
    for (const auto &[view_id, context] : view_contexts_) {
        if (activate_view_context(view_id)) invalidate_if_needed();
    }
    active_renderer_ = previous_renderer;
    scene_view_.sensor_override_ = previous_sensor;
}

void Pipeline::init() noexcept {
    activate_global_context();
}

void Pipeline::sync_output_denoise() noexcept {
    // Denoising is independent of the algorithm and framebuffer accumulation.
    renderer().integrator()->set_denoise_enabled(output_desc_.denoise);
}

void Pipeline::prepare() noexcept {
    prepare(true);
}

void Pipeline::prepare(bool allocate_framebuffer_pixels) noexcept {
    ocarina::switch_profile::Scope profile{"framebuffer.prepare", "buffers"};
    activate_global_context();
    if (!scene_view_.geometry().has_gpu_resource()) {
        scene_view_.geometry().init(device());
    }
    if (allocate_framebuffer_pixels) {
        renderer().frame_buffer()->prepare();
    } else {
        renderer().frame_buffer()->prepare(false);
    }
}

void Pipeline::register_encoded_object(vision::EncodedObject *object) noexcept {
    if (std::find(encoded_objects.cbegin(), encoded_objects.cend(), object) != encoded_objects.cend()) {
        return;
    }
    encoded_objects.push_back(object);
}

void Pipeline::deregister_encoded_object(vision::EncodedObject *object) noexcept {
    erase_if(encoded_objects, [&](const EncodedObject *iter) -> bool {
        return object == iter;
    });
}

void Pipeline::invalidate() noexcept {
    integrator()->invalidation();
    if (auto *fb = frame_buffer(); fb != nullptr && fb->enable_accumulation()) {
        stream_ << fb->clear_accumulation_history() << synchronize() << commit();
    }
}

void Pipeline::change_resolution(uint2 res) noexcept {
    activate_global_context();
    OC_INFO_FORMAT("Pipeline::change_resolution request=({}, {}), current=({}, {})",
                   res.x, res.y, resolution().x, resolution().y);
    if (all(res == resolution())) { return; }
    frame_buffer()->update_resolution(res);
    // Scene-only pipelines have no presentation image until the first render.
    // Resize an existing one for all callers, including non-editor pipelines.
    if (frame_buffer()->view_texture().valid()) frame_buffer()->prepare_view_texture();
    scene_view_.sensor()->update_resolution(res);
    integrator()->update_resolution(res);
    OC_INFO_FORMAT("Pipeline::change_resolution applied framebuffer=({}, {}), raytracing=({}, {})",
                   frame_buffer()->resolution().x, frame_buffer()->resolution().y,
                   frame_buffer()->raytracing_resolution().x, frame_buffer()->raytracing_resolution().y);
    upload_scene_bindless_array();
    upload_bindless_array();
}

void Pipeline::prepare_geometry(bool geometry_changed) noexcept {
    ocarina::switch_profile::Scope profile{"geometry.prepare", "geometry"};
    activate_global_context();
    scene_view_.update_geometry_instances();
    scene_view_.geometry().reset_device_buffer();
    scene_view_.geometry().upload(stream());
    scene_view_.geometry().build_accel(stream());
    scene_view_.geometry().upload_bindless_array(stream());
    refresh_world_bounds_dependents(geometry_changed);
}

void Pipeline::rebuild_geometry_gpu() noexcept {
    activate_global_context();
    // Retire users of the old light data before reconciling topology. This
    // rebinds surviving emitters and removes area lights whose shapes vanished.
    stream() << synchronize() << commit();
    scene_view_.fill_instances();
    prepare_geometry(true);
}

void Pipeline::update_geometry() noexcept {
    activate_global_context();
    scene_view_.update_geometry_instances();
    scene_view_.geometry().upload(stream());
    scene_view_.geometry().update_accel(stream());
    scene_view_.geometry().upload_bindless_array(stream());
    refresh_world_bounds_dependents();
    invalidate_dynamic_geometry();
}

void Pipeline::refresh_world_bounds_dependents(bool geometry_changed) noexcept {
    activate_global_context();
    scene_view_.recompute_world_bounds();
    const auto center = scene_view_.world_center();
    const auto radius = scene_view_.world_radius();
    // Compare the last consumed sphere, not recompute's return value: add/remove
    // can already have updated SceneData, and each pipeline owns its light data.
    const auto sphere = make_float4(center, radius);
    const bool radius_changed = radius != light_world_sphere_.w;
    if (any(sphere != light_world_sphere_)) {
        light_world_sphere_ = sphere;
        // Stage on the consumer stream. All compiled views retain the same
        // allocation, so no resource retirement or host wait is required.
        stream_ << scene_view_.world_sphere_.upload(&sphere);
    }
    if (!geometry_changed) {
        if (radius_changed) {
            renderer_.light_sampler()->update_world_radius(stream_);
            for (const auto &[view_id, context] : view_contexts_) {
                context->renderer.light_sampler()->update_world_radius(stream_);
            }
        }
        return;
    }

    // prepare_lights replaces encoded buffers and power-sampling tables. Drain
    // users of the old tables before replacement; compiled kernels may capture
    // their handles (and, in EInstance mode, the light values themselves).
    stream() << synchronize() << commit();
    Global::SceneGpuContextScope scope{scene_view_.geometry().bindless_array(), device()};
    auto *previous_renderer = active_renderer_;
    auto *previous_sensor = scene_view_.sensor_override_;
    // Lights themselves are shared by the views. Finish every prepare before
    // compiling any consumer of their final encoded values and sampling tables.
    activate_view_context(0u);
    renderer().prepare_lights(scene_view_);
    for (const auto &[view_id, context] : view_contexts_) {
        activate_view_context(view_id);
        renderer().prepare_lights(scene_view_);
    }
    upload_scene_bindless_array();
    upload_bindless_array();
    activate_view_context(0u);
    compile();
    invalidate();
    for (const auto &[view_id, context] : view_contexts_) {
        activate_view_context(view_id);
        compile();
        invalidate();
    }
    active_renderer_ = previous_renderer;
    scene_view_.sensor_override_ = previous_sensor;
}

void Pipeline::upload_scene_bindless_array() noexcept {
    activate_global_context();
    if (!scene_view_.geometry().has_gpu_resource()) {
        return;
    }
    scene_view_.geometry().upload_bindless_array(stream());
}

void Pipeline::upload_bindless_array() noexcept {
    ocarina::switch_profile::Scope profile{"bindless.upload", "upload"};
    activate_global_context();
    // Bindings are encoded on dispatch. Finish pending resource uploads here.
    stream_ << synchronize() << commit();
}

void Pipeline::before_render() noexcept {
    activate_global_context();
    sync_output_denoise();
    if (device().software_trace() && scene_view_.geometry().has_gpu_resource())
        scene_view_.geometry().accel().prepare_view(stream_, scene_view_.sensor()->host_c2w()[3].xyz());
    renderer().frame_buffer()->prepare_motion_history();
    stream_ << ocarina::gpu::update_debugger();
}

void Pipeline::set_output_denoise(bool denoise) noexcept {
    activate_global_context();
    output_desc_.denoise = denoise;
    sync_output_denoise();
}

void Pipeline::after_render() noexcept {
    activate_global_context();
    Env::debugger().reset_range();
    scene_view_.sensor()->after_render();
    renderer().frame_buffer()->after_render();
}

void Pipeline::upload_data() noexcept {
    activate_global_context();
    renderer().upload_data(scene_view_);
    if (scene_view_.has_changed() || renderer().has_changed()) {
        upload_scene_bindless_array();
        upload_bindless_array();
    }
    for (EncodedObject *object : encoded_objects) {
        // All views register their sensors here. Only the current view consumes
        // camera data, including the previous pose saved by after_render().
        if (auto *sensor = dynamic_cast<Sensor *>(object)) {
            if (sensor == scene_view_.sensor().get()) {
                sensor->update_data();
                stream_ << sensor->upload();
            }
            continue;
        }
        object->update_device_data();
    }
}

void Pipeline::commit_command() noexcept {
    activate_global_context();
    if (!linear_display_only_ && output_requires_gamma(output_desc_) &&
        frame_buffer()->view_texture().valid()) {
        integrator()->submit_display_pass(stream_, renderer().frame_buffer()->gamma_correct());
    }
    stream_ << synchronize();
    stream_ << commit();
}

void Pipeline::display_linear(double dt, bool accept_texture) noexcept {
    linear_display_only_ = !output_desc_.spp &&
                           !frame_buffer()->has_custom_post_processing();
    accept_linear_texture_ = accept_texture && linear_display_only_ && !frame_buffer()->enable_accumulation();
    display(dt);
    accept_linear_texture_ = false;
    linear_display_only_ = false;
}

GpuTexture2D *Pipeline::claim_linear_texture() noexcept {
    if (!accept_linear_texture_) return nullptr;
    auto *fb = frame_buffer();
    if (!fb->view_texture().valid()) fb->prepare_view_texture();
    linear_texture_written_ = true;
    return &fb->view_texture();
}

void Pipeline::display(double dt) noexcept {
    linear_texture_written_ = false;
    activate_global_context();
    if (active_renderer_ != &renderer_) {
        // Only buffer-only views can retire the previous frame's display texture.
        auto &image = frame_buffer()->view_texture();
        if (linear_display_only_) {
            if (!accept_linear_texture_ && image.valid()) image = {};
        } else if (!image.valid()) {
            frame_buffer()->prepare_view_texture();
        }
    }
    delta_time_ = dt;
    Clock clk;
    before_render();
    render(dt);
#if VISION_INTERACTIVE_AUX_WORK
    const bool poll_printer = printer_counter_.enqueue(stream_);
#endif
    commit_command();
    integrator()->resolve_gpu_timing();
#if VISION_INTERACTIVE_AUX_WORK
    const uint log_words = poll_printer ? printer_counter_.read_after_sync() : 0u;
#endif
    after_render();
    integrator()->set_cur_render_time(clk.elapse_ms());
#if VISION_INTERACTIVE_AUX_WORK
    if (Env::valid_check() || log_words) stream_ << ocarina::gpu::retrieve_prints() << commit();
#endif
}

void Pipeline::final_picture(const OutputDesc &, float4 *data) noexcept {
    frame_buffer()->download_final_picture(data);
}

}// namespace vision
