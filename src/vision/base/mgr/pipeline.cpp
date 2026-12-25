//
// Created by Zero on 04/09/2022.
//

#include "pipeline.h"
#include "core/util/switch_profile.h"
#include "interactive_runtime_switches.h"
#include "base/sensor/photosensory.h"
#include "base/color/spectrum.h"
#include "window/GUI/window.h"
#include "hotfix_runtime/engine_hotfix.h"
#include <memory>

namespace vision {
using namespace ocarina;

namespace {

vector<Pipeline *> &live_pipelines() {
    static vector<Pipeline *> pipelines;
    return pipelines;
}

[[nodiscard]] bool output_requires_gamma(const OutputDesc &desc) noexcept {
    return !(desc.fn.ends_with("exr") || desc.fn.ends_with("hdr"));
}

[[nodiscard]] bool should_gamma_correct_for_display(const OutputDesc &desc, const Window *window) noexcept {
    return window != nullptr || output_requires_gamma(desc);
}

}// namespace

Pipeline::Pipeline(const vision::PipelineDesc &desc)
    : Node(desc),
      device_(&Global::instance().device()),
      stream_(device().create_stream()),
      bindless_array_(device().create_bindless_array()) {
    live_pipelines().push_back(this);
}

Pipeline::~Pipeline() {
    std::erase(live_pipelines(), this);
}

void Pipeline::synchronize_hotfix_streams() noexcept {
    // Replacements can release resources owned by any cached renderer.
    for (auto *pipeline : live_pipelines()) {
        pipeline->stream() << synchronize() << commit();
    }
}

void Pipeline::refresh_hotfix() noexcept {
    const auto revision = Corona::Hotfix::revision();
    if (revision == hotfix_revision_) return;
    auto *previous_renderer = active_renderer_;
    auto *previous_sensor = scene_view_.sensor_override_;
    activate_global_context();
    stream() << synchronize() << commit();
    Global::SceneGpuContextScope scene_gpu_context{
        scene_view_.geometry().bindless_array(), device()};
    // Re-encode changed layouts before compiling their scene-specialized users.
    // Preserve output textures, spectrum slots and denoiser registrations.
    scene_view_.prepare_materials();
    scene_view_.medium_registry().prepare(scene_view_.geometry().bindless_array(), device());
    const auto prepare_view = [&] {
        scene_view_.sensor()->filter()->prepare();
        renderer().spectrum()->set_scene_has_dispersive_materials(
            scene_view_.material_registry().has_dispersive());
        renderer().prepare_lights(scene_view_);
    };
    activate_view_context(0u);
    prepare_view();
    for (const auto &[view_id, context] : view_contexts_) {
        activate_view_context(view_id);
        prepare_view();
    }
    for (auto *object : encoded_objects) {
        object->prepare_data();
        object->upload_immediately();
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
    hotfix_revision_ = revision;
}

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
    activate_view_context(0u);
}

void Pipeline::rebuild_view_context_renderers() noexcept {
    for (const auto &[view_id, context] : view_contexts_) {
        (void)context;
        if (!activate_view_context(view_id)) {
            continue;
        }
        renderer().prepare_lights(scene_view_);
        upload_scene_bindless_array();
        compile();
        invalidate();
    }
    activate_view_context(0u);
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

void Pipeline::on_touch(ocarina::uint2 pos) noexcept {
    Env::debugger().set_lower(pos);
    auto *fb = renderer_.frame_buffer();
    auto &buffer = fb->hit_buffer();
    stream_ << fb->compute_hit(0, pos);
    stream_ << fb->hit_buffer().download(0, 1);
    stream_ << synchronize() << commit();
    TriangleHit hit = buffer[0];
    mark_selected(hit);
}

void Pipeline::mark_selected(TriangleHit hit) noexcept {
    if (hit.is_miss()) {
        ui().set_cur_node(scene_view_.light_manager().env_light());
        return;
    }
    ShapeInstance *instance = scene_view_.get_instance(hit.inst_id);
    ui().set_cur_node(instance);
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

void Pipeline::offline_rendering() noexcept {
    invalidate();
}

void Pipeline::save_result() noexcept {
    OutputDesc desc = output_desc_;
    vector<float4> vec;
    vec.resize(pixel_num());
    final_picture(desc, vec.data());
    Image::save_image(Global::instance().scene_path() / desc.fn, PixelStorage::FLOAT4,
                      resolution(), vec.data());
    if (desc.save_exit) {
        printf("VISION_RENDER_TIME_MS=%.2f\n", integrator()->render_time());
        exit(0);
    }
    need_save_ = false;
}

void Pipeline::check_and_save() noexcept {
    if ((frame_index() == output_desc_.spp && output_desc_.spp != 0) || need_save_) {
        save_result();
    }
}

void Pipeline::update_runtime_object(const vision::IObjectConstructor *constructor) noexcept {
    auto &fb = renderer_.frame_buffer_sp();
    std::tuple tp = {addressof(fb)};
    HotfixSystem::replace_objects(constructor, tp);
    for (const auto &[view_id, context] : view_contexts_) {
        HotfixSystem::replace_objects(constructor,
            std::tuple{addressof(context->renderer.frame_buffer_sp()), addressof(context->sensor.impl())});
    }
}

void Pipeline::invalidate() noexcept {
    integrator()->invalidation();
    if (auto *fb = frame_buffer(); fb != nullptr && fb->enable_accumulation()) {
        stream_ << fb->clear_accumulation_history() << synchronize() << commit();
    }
    total_time_ = 0;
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
}

void Pipeline::refresh_world_bounds_dependents(bool geometry_changed) noexcept {
    activate_global_context();
    scene_view_.recompute_world_bounds();
    const auto center = scene_view_.world_center();
    const auto radius = scene_view_.world_radius();
    // Compare the last consumed sphere, not recompute's return value: add/remove
    // can already have updated SceneData, and each pipeline owns its light data.
    if (!geometry_changed && all(center == light_world_center_) && radius == light_world_radius_) {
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
    light_world_center_ = center;
    light_world_radius_ = radius;
}

void Pipeline::upload_scene_bindless_array() noexcept {
    activate_global_context();
    if (!scene_view_.geometry().has_gpu_resource()) {
        return;
    }
    scene_view_.geometry().upload_bindless_array(stream());
}

void Pipeline::clear_geometry() noexcept {
    activate_global_context();
    scene_view_.geometry().clear();
    scene_view_.clear_shapes();
    scene_view_.geometry().data()->clear_meshes();
}

void Pipeline::upload_bindless_array() noexcept {
    ocarina::switch_profile::Scope profile{"bindless.upload", "upload"};
    activate_global_context();
    // Bindings are encoded on dispatch. Finish pending resource uploads here.
    stream_ << synchronize() << commit();
}

void Pipeline::deregister_buffer(handle_ty index) noexcept {
    bindless_array_.remove_buffer(index);
}

void Pipeline::deregister_texture3d(handle_ty index) noexcept {
    bindless_array_.remove_texture3d(index);
}

void Pipeline::deregister_texture2d(handle_ty index) noexcept {
    bindless_array_.remove_texture2d(index);
}

void Pipeline::before_render() noexcept {
    activate_global_context();
    if (Corona::Hotfix::initialize()) {
        if (HotfixSystem::instance().is_working()) synchronize_hotfix_streams();
        Corona::Hotfix::pump();
        refresh_hotfix();
    }
    sync_output_denoise();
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
        object->update_device_data();
    }
}

void Pipeline::commit_command() noexcept {
    activate_global_context();
    if (!linear_display_only_ && should_gamma_correct_for_display(output_desc_, window_) &&
        frame_buffer()->view_texture().valid()) {
        integrator()->submit_display_pass(stream_, renderer().frame_buffer()->gamma_correct());
    }
    stream_ << synchronize();
    stream_ << commit();
}

void Pipeline::display_linear(double dt) noexcept {
    linear_display_only_ = !window_ && !need_save_ && !output_desc_.spp &&
                           !frame_buffer()->has_custom_post_processing();
    display(dt);
    linear_display_only_ = false;
}

void Pipeline::display(double dt) noexcept {
    activate_global_context();
    if (active_renderer_ != &renderer_) {
        // The editor reads the linear buffer directly. The previous display
        // completed in commit_command before we can retire its screenshot image.
        auto &image = frame_buffer()->view_texture();
        if (linear_display_only_) {
            if (image.valid()) image = {};
        } else if (!image.valid()) {
            frame_buffer()->prepare_view_texture();
        }
    }
    delta_time_ = dt;
    total_time_ += dt;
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
    double ms = clk.elapse_ms();
    integrator()->accumulate_render_time(ms);
#if VISION_INTERACTIVE_AUX_WORK
    if (Env::valid_check() || log_words) stream_ << ocarina::gpu::retrieve_prints() << commit();
#endif
}

void Pipeline::final_picture(const OutputDesc &desc, float4 *data) noexcept {
    bool gamma = output_requires_gamma(desc);
    if (window_ != nullptr) {
        window_->download_background(data);
    } else {
        frame_buffer()->download_final_picture(data);
    }
    if (!gamma && should_gamma_correct_for_display(desc, window_)) {
        auto func = [](float4 *ptr, size_t num) {
            for (size_t i = 0; i < num; ++i) {
                ptr[i] = srgb_to_linear(ptr[i]);
            }
        };
        func(data, pixel_num());
    }
}

}// namespace vision
