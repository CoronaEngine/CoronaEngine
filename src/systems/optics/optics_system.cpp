#include <systems/acoustics/acoustics_commands.h>
#include <systems/mechanics/mechanics_commands.h>
#include <systems/optics/environment_commands.h>
#include <systems/optics/optics_commands.h>
#include "camera_viewport_updates.h"
#include <utils/runtime_paths.h>
#include <utils/scene_path_key.h>
#include <diagnostics/thread_phase.h>
#include <horizon/core/logging.h>
#include <kernel/event/i_event_stream.h>
#include <resource/resource_manager.h>
#include <resource/types/image.h>
#include <resource/types/scene.h>
#include <ecs/structural_commands.h>
#include <core/shared_data_hub.h>
#include <systems/optics/optics_system.h>

#include <array>
#include <atomic>
#include <cstdio>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <span>
#include <stdexcept>
#include <system_error>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../common/shader_layouts.h"
#include "dsl/api/shader.h"
#include OCARINA_SHADER(shaders/image_readback.comp.glsl)
#include "../common/diagnostic_env.h"
#include "../common/vision_restir_settings.h"


#ifdef _WIN32
#include <Windows.h>
#endif
#include "base/import/parameter_set.h"
#include "base/import/project_desc.h"
#include "base/mgr/global.h"
#include "base/mgr/pipeline.h"
#include "core/util/switch_profile.h"
#include "generator/slang/slang_compiler.h"
#include "generator/slang/software_trace_config.h"
#include "base/mgr/scene.h"
#include "base/scattering/material.h"
#include "base/sensor/frame_buffer.h"
#include "base/sensor/light_field_types.h"
#include "base/sensor/sensor.h"
#include "gpu_runtime/runtime.h"
#include "vision/vision_geometry_adapter.h"
#include "vision/vision_material_adapter.h"
#include "vision/vision_geometry_sync_policy.h"
#include "vision/vision_skinning_bridge.h"
#include "vision/vision_camera_adapter.h"
#include "vision/vision_light_adapter.h"
#include "vision/vision_medium_adapter.h"
#include "vision/vision_render_mode_config.h"
#include "vision/vision_interop_lifetime.h"
#include "vision/vision_zero_copy_bridge.h"

namespace {

[[nodiscard]] bool env_flag_enabled(const char* name) {
    return Corona::Systems::Diagnostics::parse_env_flag(std::getenv(name));
}

[[nodiscard]] std::optional<std::uint64_t> env_u64(const char* name) {
    const char* raw = std::getenv(name);
    if (raw == nullptr || raw[0] == '\0') return std::nullopt;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(raw, &end, 0);
    if (end == raw) return std::nullopt;
    return static_cast<std::uint64_t>(value);
}

constexpr uint64_t kVisionRuntimeIdleEvictFrames = 240;

std::vector<Corona::CameraStateUpdateCommand> apply_pending_camera_state_updates() {
    auto& hub = Corona::SharedDataHub::instance();
    auto updates = hub.drain_camera_state_updates();
    if (updates.empty()) {
        return updates;
    }

    auto camera_storage = Corona::Ecs::all_components<Corona::CameraDevice>();
    for (const auto& update : updates) {
        if (auto camera = Corona::find_camera(update.camera_handle)) {
            if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::Projection)) {
                camera->projection_x_sign = update.projection_x_sign;
                camera->near_plane = update.near_plane;
                camera->far_plane = update.far_plane;
            }
            if (Corona::has_camera_state_field(
                    update.fields, Corona::CameraStateUpdateField::Surface)) {
                camera->window = update.window;
                camera->follows_default_surface = false;
                camera->viewport_rect_active = false;
            }
            if (Corona::has_camera_state_field(
                    update.fields, Corona::CameraStateUpdateField::Size)) {
                camera->width = update.width;
                camera->height = update.height;
                camera->aspect = static_cast<float>(update.width) /
                                 static_cast<float>(update.height);
            }
            if (Corona::has_camera_state_field(
                    update.fields, Corona::CameraStateUpdateField::VisionRenderMode)) {
                camera->vision_render_mode = update.vision_render_mode;
            }
            if (Corona::has_camera_state_field(
                    update.fields, Corona::CameraStateUpdateField::VisionDenoise)) {
                camera->vision_denoise = update.vision_denoise;
            }
            if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::VisionDenoiser)) {
                camera->vision_denoiser = update.vision_denoiser;
            }
            if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::VisionReblurSettings)) {
                camera->vision_reblur_settings = update.vision_reblur_settings;
            }
            if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::VisionPtSettings)) {
                camera->vision_pt_settings = update.vision_pt_settings;
            }
            if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::VisionRestirSettings)) {
                camera->vision_restir_settings = update.vision_restir_settings;
            }
            if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::VisionRelaxSettings)) {
                camera->vision_relax_settings = update.vision_relax_settings;
            }
            if (Corona::has_camera_state_field(
                    update.fields, Corona::CameraStateUpdateField::VisionAccumulation)) {
                camera->vision_accumulation = update.vision_accumulation;
            }
            if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::VisionSuperResolution)) {
                camera->vision_super_resolution = update.vision_super_resolution;
            }
            if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::VisionFrameGeneration)) {
                camera->vision_frame_generation = update.vision_frame_generation;
            }
            if (Corona::has_camera_state_field(
                    update.fields, Corona::CameraStateUpdateField::VisionStablePlanes)) {
                camera->vision_stable_planes = update.vision_stable_planes;
            }
            if (Corona::has_camera_state_field(
                    update.fields, Corona::CameraStateUpdateField::ViewState)) {
                camera->view_open = update.view_open;
            }
            if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::Viewport)) {
                // 视口矩形 + 渲染目标尺寸 + surface 归属：原 CameraViewportUpdateCommand 的语义。
                Corona::Systems::apply_camera_viewport_update(hub, update);
            }            if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::ViewState) ||
                Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::ViewSettings)) {
                camera->view_x = update.view_x;
                camera->view_y = update.view_y;
                camera->view_width = update.view_width;
                camera->view_height = update.view_height;
                camera->move_speed = update.move_speed;
            }
        }
    }
    return updates;
}

void acknowledge_camera_state_updates(const std::vector<Corona::CameraStateUpdateCommand>& updates) {
    auto& hub = Corona::SharedDataHub::instance();
    for (const auto& update : updates) {
        // Retire requests only after the committed snapshot is published.
        // A newer request may arrive during this batch; its sequence must survive.
        if (Corona::has_camera_state_field(
                update.fields, Corona::CameraStateUpdateField::VisionDenoise)) {
            hub.acknowledge_camera_vision(update.camera_handle, Corona::CameraVisionSetting::Denoise, update.sequence);
        }
        if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::VisionDenoiser)) {
            hub.acknowledge_camera_vision(update.camera_handle, Corona::CameraVisionSetting::Denoiser, update.sequence);
        }
        if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::VisionReblurSettings)) {
            hub.acknowledge_camera_vision(update.camera_handle, Corona::CameraVisionSetting::ReblurSettings, update.sequence);
        }
        if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::VisionPtSettings)) {
            hub.acknowledge_camera_vision(update.camera_handle, Corona::CameraVisionSetting::PtSettings, update.sequence);
        }
        if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::VisionRestirSettings)) {
            hub.acknowledge_camera_vision(update.camera_handle, Corona::CameraVisionSetting::RestirSettings, update.sequence);
        }
        if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::VisionRelaxSettings)) {
            hub.acknowledge_camera_vision(update.camera_handle, Corona::CameraVisionSetting::RelaxSettings, update.sequence);
        }
        if (Corona::has_camera_state_field(
                update.fields, Corona::CameraStateUpdateField::VisionAccumulation)) {
            hub.acknowledge_camera_vision(update.camera_handle, Corona::CameraVisionSetting::Accumulation, update.sequence);
        }
        if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::VisionSuperResolution)) {
            hub.acknowledge_camera_vision(update.camera_handle, Corona::CameraVisionSetting::SuperResolution, update.sequence);
        }
        if (Corona::has_camera_state_field(update.fields, Corona::CameraStateUpdateField::VisionFrameGeneration)) {
            hub.acknowledge_camera_vision(update.camera_handle, Corona::CameraVisionSetting::FrameGeneration, update.sequence);
        }
        if (Corona::has_camera_state_field(
                update.fields, Corona::CameraStateUpdateField::VisionStablePlanes)) {
            hub.acknowledge_camera_vision(update.camera_handle, Corona::CameraVisionSetting::StablePlanes, update.sequence);
        }
    }
}

void apply_pending_camera_moves() {
    auto& hub = Corona::SharedDataHub::instance();
    auto moves = hub.drain_camera_moves();
    if (moves.empty()) {
        return;
    }

    auto camera_storage = Corona::Ecs::all_components<Corona::CameraDevice>();
    for (const auto& move : moves) {
        if (auto camera = Corona::find_camera(move.camera_handle)) {
            camera->position = move.position;
            camera->forward = move.forward;
            camera->world_up = move.world_up;
            camera->fov = move.fov;
        }
    }
}

void apply_pending_camera_releases() {
    auto& hub = Corona::SharedDataHub::instance();
    for (const auto& release : hub.drain_camera_releases()) {
        hub.clear_camera_state_updates(release.camera_handle);
        Corona::Ecs::destroy(release.camera_handle);
    }
}

[[nodiscard]] auto make_default_vision_project_desc() -> vision::ProjectDesc {
    // Each *Desc has in-class default initializers; the overridden
    // init(const ParameterSet&) is only used for JSON-driven configuration.
    // The ParameterSet MUST wrap an empty JSON *object* (not a default-
    // constructed null): NodeDesc::set_parameter() asserts is_object() and the
    // various init() helpers call ps.value("param", ...)/set_parameter(), which
    // raise nlohmann type_errors on a null payload. Because nlohmann is built
    // with JSON_NOEXCEPTION here, that surfaces as abort()/SIGABRT instead of a
    // catchable std::exception, crashing before any pipeline plugin is created.
    const vision::ParameterSet empty_ps{vision::DataWrap::object()};
    vision::ProjectDesc project_desc;
    // Engine-built scenes render camera contexts.
    // Keep the unused base renderer's path/history resources deferred.
    // Preparing it at the viewport resolution can duplicate gigabytes of state.
    project_desc.pipeline_desc.init(vision::ParameterSet{vision::DataWrap{
        {"param", {{"defer_base_compile", true}}}}});
    project_desc.renderer_desc.sampler_desc.init(empty_ps);
    project_desc.renderer_desc.spectrum_desc.init(empty_ps);
    // Default for pipelines without ReSTIR.
    project_desc.renderer_desc.light_sampler_desc.init(vision::ParameterSet{vision::DataWrap{
        {"type", "uniform"}, {"param", {{"env_separate", false}}}}});
    project_desc.renderer_desc.integrator_desc.init(empty_ps);
    project_desc.renderer_desc.render_setting.init(empty_ps);
    project_desc.scene_desc.sensor_desc.init(empty_ps);
    project_desc.output_desc.init(empty_ps);
    return project_desc;
}

void bind_pipeline_scene_resource_early(
    vision::Pipeline& pipeline,
    const std::shared_ptr<Corona::Systems::Vision::VisionSceneResource>& scene_resource) {
    if (!scene_resource) {
        return;
    }
    if (scene_resource->has_logical_scene()) {
        return;
    }

    auto logical_scene = std::make_shared<vision::SceneData>();
    scene_resource->set_logical_scene(logical_scene);
    pipeline.bind_shared_scene_data(std::move(logical_scene));
}

[[nodiscard]] auto create_vision_pipeline(
    Corona::CameraVisionRenderMode mode,
    const std::shared_ptr<Corona::Systems::Vision::VisionSceneResource>& scene_resource,
    bool participating_media = false)
    -> ocarina::SP<vision::Pipeline> {
    auto project_desc = make_default_vision_project_desc();
    project_desc.renderer_desc.integrator_desc.sub_type =
        mode == Corona::CameraVisionRenderMode::ReSTIR ? "rt" : "pt";
    if (mode == Corona::CameraVisionRenderMode::ReSTIR) {
        // GI draws just one light per vertex. Power sampling also excludes
        // the zero-radiance sky placeholder when local lights are present.
        project_desc.renderer_desc.light_sampler_desc.sub_type = "power";
        auto data = vision::DataWrap::object();
        Corona::Systems::Vision::configure_vision_scene_for_mode(data, mode);
        project_desc.renderer_desc.integrator_desc.init(
            vision::ParameterSet{data["render"]["integrator"]});
    } else if (participating_media) {
        project_desc.renderer_desc.integrator_desc.init(vision::ParameterSet{
            vision::DataWrap{{"type", "pt"}, {"param", {{"participating_media", true}}}}});
    }
    if (mode != Corona::CameraVisionRenderMode::SSAT) {
        project_desc.pipeline_desc.frame_buffer_desc.init(vision::ParameterSet{
            vision::DataWrap{{"type", "normal"},
                             {"param", {{"accumulation", mode == Corona::CameraVisionRenderMode::ProgressivePathTracing}}}}});
    }
    project_desc.output_desc.denoise =
        Corona::Systems::Vision::vision_render_mode_uses_denoise(mode);
    auto pipeline = vision::Node::create_shared<vision::Pipeline>(project_desc.pipeline_desc);
    if (!pipeline) {
        return {};
    }
    bind_pipeline_scene_resource_early(*pipeline, scene_resource);
    pipeline->init_project(project_desc);
    pipeline->init();
    pipeline->set_output_denoise(project_desc.output_desc.denoise);
    return pipeline;
}

void prepare_enabled_denoiser_for_runtime_switch(vision::Pipeline& pipeline) {
    auto* integrator = pipeline.renderer().integrator().get();
    auto* illum = dynamic_cast<vision::IlluminationIntegrator*>(integrator);
    if (illum == nullptr) {
        return;
    }
    auto* denoiser = illum->denoiser();
    if (denoiser == nullptr || !denoiser->enabled() || denoiser->has_prepared_resources()) {
        return;
    }
    vision::Global::SceneGpuContextScope scene_gpu_context{
        pipeline.scene().geometry().bindless_array(),
        pipeline.scene().geometry().gpu_resource()->device()};
    denoiser->prepare();
    denoiser->compile();
    pipeline.upload_bindless_array();
}

[[nodiscard]] auto select_scene_camera_handle(const Corona::SceneDevice& scene) -> std::uintptr_t {
    if (scene.active_camera_handle != 0 &&
        std::find(scene.camera_handles.begin(),
                  scene.camera_handles.end(),
                  scene.active_camera_handle) != scene.camera_handles.end()) {
        return scene.active_camera_handle;
    }
    return scene.camera_handles.empty() ? 0 : scene.camera_handles.front();
}

void apply_pending_default_surface_camera_update() {
    auto& hub = Corona::SharedDataHub::instance();
    const auto update = hub.default_surface();
    // Re-evaluate the active camera even if the extent did not change. A
    // camera that lost the default route must not keep drawing into it.
    for (const auto& scene : Corona::all_scenes()) {
        const auto selected = scene.enabled ? select_scene_camera_handle(scene) : 0;
        for (const auto handle : scene.camera_handles) {
            auto* camera = Corona::find_camera(handle);
            if (!camera || !camera->follows_default_surface) continue;
            if (!update || handle != selected) {
                camera->window = {};
                continue;
            }
            camera->window = update->window;
            camera->width = update->width;
            camera->height = update->height;
            camera->aspect = static_cast<float>(update->width) / static_cast<float>(update->height);
        }
    }
}

struct VisionModeSelection {
    bool has_visible_camera{false};
    Corona::CameraVisionRenderMode mode{Corona::kDefaultVisionRenderMode};
    std::uintptr_t selected_camera{0};
    bool conflict{false};
    std::size_t conflict_signature{0};
    std::string conflict_summary;

    void add(std::uintptr_t camera, Corona::CameraVisionRenderMode requested_mode) {
        if (!has_visible_camera) {
            has_visible_camera = true;
            mode = requested_mode;
            selected_camera = camera;
        } else if (requested_mode != mode) {
            conflict = true;
        }
        if (!conflict_summary.empty()) conflict_summary.append(", ");
        conflict_summary.append("camera ").append(std::to_string(camera)).append("=");
        conflict_summary.append(Corona::Systems::Vision::vision_render_mode_name(requested_mode));
        conflict_signature = std::hash<std::string>{}(conflict_summary);
    }
};

template<typename Views>
[[nodiscard]] VisionModeSelection select_vision_render_mode(const Views& views) {
    VisionModeSelection selection;
    for (const auto& view : views)
        if (!view.participating_media) selection.add(view.camera_handle, view.vision_mode);
    return selection;
}

[[nodiscard]] bool camera_uses_vision_media(const Corona::CameraDevice& camera) {
    using namespace Corona::Systems::Vision;
    if (!vision_media_enabled(camera.vision_render_mode, camera.vision_accumulation,
                              camera.vision_denoise, true)) return false;
    // Settings are typed JSON on the component (no wire-format round trip).
    const auto& settings = camera.vision_pt_settings;
    const auto requested = settings.find("participating_media");
    return requested != settings.end() && requested->is_boolean() && requested->get<bool>();
}

void add_vision_media_feedback(vision::DataWrap& settings, std::size_t imported_media_count,
                               std::size_t boundary_count, bool enabled) {
    settings["imported_media_count"] = imported_media_count;
    settings["medium_boundary_count"] = boundary_count;
    settings["media_enabled"] = enabled;
}

[[nodiscard]] std::optional<Corona::CameraDevice> active_scene_camera_values() {
    auto& hub = Corona::SharedDataHub::instance();
    for (const auto& scene : Corona::all_scenes()) {
        if (!scene.enabled) continue;
        const auto handle = select_scene_camera_handle(scene);
        if (auto camera = Corona::find_camera(handle)) return *camera;
    }
    return std::nullopt;
}

[[nodiscard]] Corona::EnvironmentDevice vision_environment_for_scene(const Corona::SceneDevice& scene) {
    if (scene.environment != 0) {
        if (const auto* env = Corona::Ecs::try_get<Corona::EnvironmentDevice>(scene.environment)) {
            return *env;
        }
    }
    Corona::EnvironmentDevice dark{};
    dark.sun_intensity = 0.0f;
    dark.sky_intensity = 0.0f;
    return dark;
}

// EngineBuilt currently represents the single enabled Corona scene. Never use
// EnvironmentDevice's bright defaults when that scene has no environment.
[[nodiscard]] Corona::EnvironmentDevice engine_vision_environment() {
    for (const auto& scene : Corona::all_scenes()) {
        if (scene.enabled) return vision_environment_for_scene(scene);
    }
    return vision_environment_for_scene(Corona::SceneDevice{});
}

[[nodiscard]] VisionModeSelection select_visible_vision_render_mode(
    const std::function<bool(std::uintptr_t)>& pending_capture = {}) {
    VisionModeSelection selection;

    for (const auto& scene : Corona::all_scenes()) {
        if (!scene.enabled) continue;
        for (const auto camera_handle : scene.camera_handles) {
            auto camera =
                Corona::find_camera(camera_handle);
            if (!camera ||
                (!camera->window && (!pending_capture || !pending_capture(camera_handle)))) {
                continue;
            }

            selection.add(camera_handle, camera->vision_render_mode);
        }
    }

    return selection;
}

void log_vision_pipeline_diagnostics(vision::Pipeline& pipeline,
                                     const std::string& label) {
    auto* fb = pipeline.frame_buffer();
    if (fb == nullptr) {
        CFW_LOG_WARNING("OpticsSystem: Vision pipeline {} has no framebuffer", label);
        return;
    }

    const auto pixel_res = fb->resolution();
    const auto raytracing_res = fb->raytracing_resolution();
    const bool lightfield =
        dynamic_cast<const vision::ILightFieldFrameBuffer*>(fb) != nullptr;
    const bool output_denoise = pipeline.output_desc().denoise;

    std::string denoiser_type = "none";
    bool denoiser_enabled = false;
    bool denoiser_supports_lightfield = false;
    if (auto* integrator = pipeline.renderer().integrator().get()) {
        if (auto* illum = dynamic_cast<vision::IlluminationIntegrator*>(integrator)) {
            if (auto* denoiser = illum->denoiser()) {
                denoiser_type = std::string(denoiser->impl_type());
                denoiser_enabled = denoiser->enabled();
                denoiser_supports_lightfield = denoiser->supports_lightfield();
            }
        }
    }

    const bool ssat_active = lightfield &&
                             denoiser_type == "SSAT" &&
                             denoiser_enabled &&
                             output_denoise &&
                             denoiser_supports_lightfield;

    CFW_LOG_INFO(
        "OpticsSystem: Vision pipeline {} framebuffer={}, pixel_res=({}, {}), "
        "raytracing_res=({}, {}), lightfield={}, denoiser={}, "
        "denoiser_enabled={}, output_denoise={}, SSAT active={}",
        label,
        std::string(fb->impl_type()),
        pixel_res.x,
        pixel_res.y,
        raytracing_res.x,
        raytracing_res.y,
        lightfield,
        denoiser_type,
        denoiser_enabled,
        output_denoise,
        ssat_active);
}

std::string describe_vision_pipeline_key(
    const Corona::Systems::Vision::VisionPipelineKey& key) {
    auto name = std::string(Corona::Systems::Vision::vision_render_mode_name(key.mode));
    if (key.participating_media) name += " with participating media";
    return name;
}


std::array<float, 16> flatten_vision_matrix(const vision::float4x4& matrix) {
    std::array<float, 16> result{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            result[static_cast<std::size_t>(col * 4 + row)] = matrix[col][row];
        }
    }
    return result;
}

vision::float4x4 unflatten_vision_matrix(const std::array<float, 16>& values) {
    auto result = vision::make_float4x4(1.f);
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            result[col][row] = values[static_cast<std::size_t>(col * 4 + row)];
        }
    }
    return result;
}

void sync_logical_instances_from_pipeline_scene(
    Corona::Systems::Vision::VisionSceneResource& scene_resource,
    vision::Scene& scene) {
    std::vector<Corona::Systems::Vision::VisionLogicalInstanceRecord> records;
    auto& groups = scene.groups();
    for (std::size_t group_index = 0; group_index < groups.size(); ++group_index) {
        auto& group = groups[group_index];
        if (!group) {
            continue;
        }
        group->for_each([&](vision::SP<vision::ShapeInstance> instance, vision::uint instance_index) {
            if (!instance) {
                return;
            }
            records.push_back({
                .key = {.shape_index = static_cast<int>(group_index),
                        .instance_index = static_cast<int>(instance_index)},
                .actor_handle = 0,
                .transform_signature = 0,
                .object_to_world = flatten_vision_matrix(instance->handle().o2w()),
            });
        });
    }
    scene_resource.replace_logical_instances(std::move(records));
}

void apply_logical_instances_to_pipeline_scene(
    const Corona::Systems::Vision::VisionSceneResource& scene_resource,
    vision::Scene& scene) {
    auto& groups = scene.groups();
    for (const auto& [key, record] : scene_resource.logical_instances) {
        if (key.shape_index < 0 || key.instance_index < 0) {
            continue;
        }
        const auto group_index = static_cast<std::size_t>(key.shape_index);
        if (group_index >= groups.size() || !groups[group_index]) {
            continue;
        }
        auto& group = groups[group_index];
        bool applied = false;
        group->for_each([&](vision::SP<vision::ShapeInstance> instance,
                            vision::uint instance_index) {
            if (applied || !instance ||
                static_cast<int>(instance_index) != key.instance_index) {
                return;
            }
            instance->set_o2w(unflatten_vision_matrix(record.object_to_world));
            instance->init_aabb();
            applied = true;
        });
    }

    for (auto& group : groups) {
        if (!group) {
            continue;
        }
        group->aabb = vision::Box3f{};
        group->for_each([&](vision::SP<vision::ShapeInstance> instance, vision::uint) {
            if (instance) {
                group->aabb.extend(instance->aabb);
            }
        });
    }
    scene.fill_instances();
}

void bind_pipeline_scene_gpu_resource(
    vision::Pipeline& pipeline,
    Corona::Systems::Vision::VisionSceneResource& scene_resource,
    Corona::CameraVisionRenderMode mode) {
    ocarina::switch_profile::Scope profile{"scene.bind_gpu_resource", "geometry"};
    if (!scene_resource.has_logical_scene()) {
        scene_resource.set_logical_scene(pipeline.shared_scene_data());
    }

    const bool created_gpu_resource = !pipeline.scene().geometry().has_gpu_resource();
    auto scene_gpu_resource = pipeline.scene().geometry().gpu_resource();
    if (!scene_gpu_resource) {
        scene_gpu_resource = std::make_shared<vision::GeometryGpuResource>(
            pipeline.device());
    }
    if (created_gpu_resource) {
        CFW_LOG_INFO(
            "OpticsSystem: created per-runtime Vision scene GPU view "
            "(mode={})",
            std::string(Corona::Systems::Vision::vision_render_mode_name(mode)));
    } else {
        CFW_LOG_INFO(
            "OpticsSystem: reusing per-runtime Vision scene GPU view "
            "(mode={})",
            std::string(Corona::Systems::Vision::vision_render_mode_name(mode)));
    }
    pipeline.scene().bind_geometry_gpu_resource(std::move(scene_gpu_resource));
    if (scene_resource.logical_instance_count() == 0u) {
        sync_logical_instances_from_pipeline_scene(scene_resource, pipeline.scene());
    } else {
        apply_logical_instances_to_pipeline_scene(scene_resource, pipeline.scene());
    }
}

}  // namespace

namespace Corona::Systems {

Kernel::ComponentAccess OpticsSystem::component_access() const {
    Kernel::ComponentAccess access;
    access.write<OpticsDevice, CameraDevice, ImageDevice>()
          .read<Ecs::Transform, GeometryDevice, OpticsDevice, CameraDevice,
                SceneDevice, EnvironmentDevice, ActorDevice, ProfileDevice,
                AcousticsDevice, MechanicsDevice>();
    return access;
}

namespace {
constexpr auto kScreenshotRequestTimeout = std::chrono::seconds(30);
}

struct OpticsSystem::Hardware {
    Gpu::Queue executor;
    Gpu::Submission last_receipt;
    ComputePipeline<> screenshot_readback{
        Gpu::Stages::computeStage<Gpu::Stages::ReadbackPush>(ocarina::shader_library::image_readback_comp_glsl)};
};

struct OpticsSystem::VisionPipelineRuntime {
    ocarina::SP<vision::Pipeline> pipeline;
    std::shared_ptr<VisionSceneResource> scene_resource;
    Corona::CameraVisionRenderMode mode{Corona::kDefaultVisionRenderMode};
    uint64_t last_used_frame{0};
    uint64_t scene_gpu_transform_version{0};
    bool engine_geometry_ready{false};
    bool engine_geometry_available{false};
    bool waiting_for_initial_imports{false};
    bool participating_media{false};
    std::shared_ptr<const nlohmann::json> authored_media;
    std::size_t applied_signature{0};
    std::size_t pending_signature{0};
    uint32_t rebuild_retries{0};
    Vision::VisionGeometrySyncDebounce geometry_debounce;
    std::unique_ptr<Vision::VisionSkinningBridge> skinning;
    std::vector<Vision::VisionInstanceTransform> instance_transforms;
    Vision::VisionMaterialBindings material_bindings;
    Vision::StandardMaterialSlots standard_materials;
    std::unordered_set<EntityId> maskable_optics;
    bool transforms_pending{};
    bool visibility_pending{};
    bool skinning_ready{true};

    void bind_dynamic_geometry(Vision::VisionBuildResult& result) {
        material_bindings = std::move(result.material_bindings);
        instance_transforms = std::move(result.transforms);
        maskable_optics.clear();
        if (!pipeline->device().software_trace() || ocarina::detail::software_clipmap_enabled()) {
            for (const auto& binding : instance_transforms)
                if (binding.optics) maskable_optics.insert(binding.optics);
        } else {
            for (auto& binding : instance_transforms) binding.optics = 0;
        }
        transforms_pending = false;
        visibility_pending = false;
        auto& meshes = result.skinned_meshes;
        skinning = meshes.empty() && instance_transforms.empty() ? nullptr : std::make_unique<Vision::VisionSkinningBridge>(pipeline->device(), std::move(meshes));
        skinning_ready = true;
    }
    std::optional<Vision::VisionLightingState> engine_lighting;
    std::chrono::steady_clock::time_point next_geometry_retry{};

    // Per-view display shaders and scratch storage for bloom and exposure.
    std::unordered_map<std::uintptr_t, std::unique_ptr<Vision::VisionZeroCopyBridge>> bridges;
    std::unordered_map<std::uintptr_t, std::pair<std::string, bool>> incompatible_views;
    std::unordered_set<std::uintptr_t> retained_contexts;
    std::unordered_map<std::uintptr_t, bool> view_denoise_states;
    std::unordered_map<std::uintptr_t, CameraVisionDenoiser> view_denoiser_types;
    std::unordered_map<std::uintptr_t, Gpu::Submission> interop_submissions;
    Gpu::Queue* interop_executor{nullptr};

    void wait_for_interop_submission(EntityId camera_handle,
                                     std::string_view reason,
                                     bool log_wait = true) noexcept {
        auto receipt_it = interop_submissions.find(camera_handle);
        if (receipt_it == interop_submissions.end()) {
            return;
        }
        if (receipt_it->second.serial == 0) {
            interop_submissions.erase(receipt_it);
            return;
        }
        if (interop_executor == nullptr) {
            CFW_LOG_ERROR(
                "OpticsSystem: cannot wait for Vision interop submission before {} "
                "(camera={}, receipt_serial={})",
                reason,
                camera_handle,
                receipt_it->second.serial);
            return;
        }

        if (log_wait) {
            CFW_LOG_INFO(
                "OpticsSystem: waiting for Vision interop submission before {} "
                "(camera={}, receipt_serial={})",
                reason,
                camera_handle,
                receipt_it->second.serial);
        }
        try {
            interop_executor->wait_idle(receipt_it->second);
        } catch (const std::exception& e) {
            CFW_LOG_ERROR(
                "OpticsSystem: Vision interop wait failed before {} "
                "(camera={}, receipt_serial={}, error={})",
                reason,
                camera_handle,
                receipt_it->second.serial,
                e.what());
        }
        interop_submissions.erase(receipt_it);
    }

    void commit_and_clear_contexts() noexcept {
        CFW_LOG_INFO(
            "OpticsSystem: Vision runtime teardown begin "
            "(bridges={}, interop_submissions={}, contexts={})",
            bridges.size(),
            interop_submissions.size(),
            retained_contexts.size());
        if (pipeline) {
            CFW_LOG_INFO("OpticsSystem: Vision runtime teardown committing compute work");
            pipeline->commit_command();
            CFW_LOG_INFO("OpticsSystem: Vision runtime teardown compute work committed");
        }
        Vision::drain_vision_interop_submissions(
            interop_submissions,
            [&](EntityId camera_handle, const Gpu::Submission& receipt) {
                if (interop_executor == nullptr) {
                    CFW_LOG_ERROR(
                        "OpticsSystem: missing executor while draining Vision interop submission "
                        "(camera={}, receipt_serial={})",
                        camera_handle,
                        receipt.serial);
                    return;
                }
                CFW_LOG_INFO(
                    "OpticsSystem: draining Vision interop submission "
                    "(camera={}, receipt_serial={})",
                    camera_handle,
                    receipt.serial);
                try {
                    interop_executor->wait_idle(receipt);
                } catch (const std::exception& e) {
                    CFW_LOG_ERROR(
                        "OpticsSystem: failed to drain Vision interop submission "
                        "(camera={}, receipt_serial={}, error={})",
                        camera_handle,
                        receipt.serial,
                        e.what());
                }
            },
            [&] {
                CFW_LOG_INFO("OpticsSystem: releasing Vision camera interop resources");
                clear_camera_runtime_state();
            });
        if (pipeline) {
            CFW_LOG_INFO("OpticsSystem: clearing Vision view contexts");
            pipeline->clear_view_contexts();
        }
        CFW_LOG_INFO("OpticsSystem: Vision runtime teardown complete");
    }

    void clear_camera_runtime_state() noexcept {
        bridges.clear();
        incompatible_views.clear();
        retained_contexts.clear();
        view_denoise_states.clear();
        view_denoiser_types.clear();
    }

    void bind_shared_scene_gpu_resource() {
        if (!pipeline || !scene_resource) {
            return;
        }
        const bool needs_geometry_prepare =
            !pipeline->scene().geometry().has_gpu_resource();
        bind_pipeline_scene_gpu_resource(
            *pipeline, *scene_resource, mode);
        if (needs_geometry_prepare) {
            pipeline->prepare_geometry();
        }
        scene_gpu_transform_version = scene_resource->logical_transform_version;
    }

    void upload_shared_scene_transforms_if_needed() {
        if (!pipeline || !scene_resource ||
            scene_gpu_transform_version == scene_resource->logical_transform_version) {
            return;
        }
        apply_logical_instances_to_pipeline_scene(*scene_resource, pipeline->scene());
        pipeline->activate_view_context(0u);
        pipeline->update_geometry();
        pipeline->invalidate_all_view_contexts();
        scene_gpu_transform_version = scene_resource->logical_transform_version;
    }

    void wait_for_geometry_users() {
        pipeline->commit_command();
        for (const auto& [camera, receipt] : interop_submissions) {
            if (receipt.serial == 0) continue;
            if (!interop_executor) throw std::runtime_error("missing geometry interop executor");
            interop_executor->wait_idle(receipt);
        }
        interop_submissions.clear();
    }



    void reset_pipeline(ocarina::SP<vision::Pipeline> next_pipeline,
                        Corona::CameraVisionRenderMode next_mode) {
        commit_and_clear_contexts();
        standard_materials.clear();
        pipeline = std::move(next_pipeline);
        mode = next_mode;
        scene_gpu_transform_version = 0;
        engine_geometry_ready = false;
        engine_geometry_available = false;
        waiting_for_initial_imports = false;
        geometry_debounce.reset();
        engine_lighting.reset();
        next_geometry_retry = {};
        bind_shared_scene_gpu_resource();
    }
};

bool OpticsSystem::prepare_vision_camera_view(VisionPipelineRuntime& runtime,
                                            EntityId camera_handle,
                                            uint32_t width, uint32_t height,
                                            bool denoise, bool accumulation, bool stable_planes,
                                            CameraVisionDenoiser denoiser,
                                            const nlohmann::json& reblur_settings,
                                            const nlohmann::json& relax_settings,
                                            const nlohmann::json& pt_settings,
                                            const nlohmann::json& restir_settings,
                                            VisionCameraFeedback* deferred_feedback,
                                            std::size_t imported_media_count) {
    ocarina::switch_profile::Scope profile{"view.prepare", "view"};
    auto& pipeline = runtime.pipeline;
    if (!pipeline || camera_handle == 0) return false;
    VisionCameraFeedback feedback;
    pipeline->activate_global_context();
    const auto resolution = ocarina::make_uint2(std::max(width, 1u), std::max(height, 1u));
    bool view_created = false;
    if (runtime.mode == CameraVisionRenderMode::SSAT) denoiser = CameraVisionDenoiser::Scene;
    if (pipeline->has_view_context(camera_handle)) {
        if (!pipeline->activate_view_context(camera_handle)) return false;
        const auto* fb = pipeline->frame_buffer();
        const auto state = runtime.view_denoise_states.find(camera_handle);
        // PT enable toggles select its lobe producer; ReSTIR kernels are reused. Changing the denoiser type
        // rebuilds this view so REBLUR's lobe producers and history agree.
        // SSAT also needs recreation for its GBuffer callbacks.
        const bool recreate = !fb || fb->resolution().x != resolution.x ||
                              fb->resolution().y != resolution.y ||
                              state == runtime.view_denoise_states.end() ||
                              runtime.view_denoiser_types.at(camera_handle) != denoiser ||
                              (runtime.mode == CameraVisionRenderMode::SSAT &&
                               state->second != denoise);
        if (recreate) {
            pipeline->commit_command();
            runtime.wait_for_interop_submission(camera_handle, "view context recreation");
            runtime.bridges.erase(camera_handle);
            runtime.retained_contexts.erase(camera_handle);
            runtime.view_denoise_states.erase(camera_handle);
            runtime.view_denoiser_types.erase(camera_handle);
            pipeline->remove_view_context(camera_handle);
        }
    }
    if (!pipeline->has_view_context(camera_handle)) {
        // Renderer preparation must see the desired state so it allocates denoiser
        // buffers and registers the GBuffer callback before compiling kernels.
        pipeline->activate_view_context(0u);
        pipeline->set_output_denoise(denoise);
        const auto type = denoiser == CameraVisionDenoiser::ReBLUR ? "ReBLUR" :
                          denoiser == CameraVisionDenoiser::ReLAX ? "ReLAX" : "";
        const bool created = pipeline->create_view_context(camera_handle, resolution, type);
        pipeline->activate_view_context(0u);
        pipeline->set_output_denoise(Vision::vision_render_mode_uses_denoise(runtime.mode));
        if (!created) {
            CFW_LOG_ERROR("OpticsSystem: unable to allocate Vision view context for camera {}",
                          camera_handle);
            return false;
        }
        runtime.view_denoise_states[camera_handle] = denoise;
        runtime.view_denoiser_types[camera_handle] = denoiser;
        view_created = true;
    }
    if (!pipeline->activate_view_context(camera_handle)) return false;
    pipeline->renderer().integrator()->set_stable_planes_enabled(stable_planes);
    const bool is_restir = runtime.mode == CameraVisionRenderMode::ReSTIR;
    if (is_restir || runtime.mode == CameraVisionRenderMode::PathTracing ||
        runtime.mode == CameraVisionRenderMode::ProgressivePathTracing) {
        auto* integrator = pipeline->renderer().integrator().get();
        const auto& json = is_restir ? restir_settings : pt_settings;
        auto overrides = json.is_object() ? json : vision::DataWrap::object();
        if (!is_restir) {
            overrides["participating_media"] = runtime.participating_media;
            if (!runtime.participating_media && overrides.contains("medium_diagnostics"))
                overrides["medium_diagnostics"] = false;
        }
        const bool changed = integrator->set_settings(overrides);
        if (changed) pipeline->invalidate();
        if (is_restir) {
            if (Vision::validate_restir_settings(overrides).empty()) {
                // Media counts and the effective policy reach the editor every frame: the
                // request cannot know whether the runtime mode denied participating media.
                auto effective = integrator->settings();
                add_vision_media_feedback(effective, imported_media_count, 0, false);
                feedback.restir_effective = effective;
                feedback.restir_applied = json;
            }
        } else {
            auto effective = integrator->settings();
            add_vision_media_feedback(effective, imported_media_count,
                                      pipeline->scene().geometry().boundary_count(),
                                      runtime.participating_media);
            feedback.pt_effective = effective;
        }
    }
    if (auto* illumination = dynamic_cast<vision::IlluminationIntegrator*>(pipeline->renderer().integrator().get())) {
        if (auto* filter = illumination->denoiser(); filter && filter->set_reblur_settings(reblur_settings)) {
            pipeline->invalidate();
            feedback.reblur_effective = filter->reblur_settings();
        }
        feedback.reblur_contexts = illumination->reblur_context_settings();
        if (auto* filter = illumination->denoiser(); filter && filter->impl_type() == "ReLAX") {
            const bool changed = filter->set_relax_settings(relax_settings);
            if (changed) pipeline->invalidate();
            if (view_created || changed) {
                feedback.relax_effective = filter->relax_settings();
            }
        }
    }
    // Output settings are shared by the pipeline, while renderers and histories
    // belong to cameras. Restore the active camera's preference on every visit.
    pipeline->set_output_denoise(denoise);
    auto& denoise_state = runtime.view_denoise_states.at(camera_handle);
    if (denoise_state != denoise) {
        pipeline->commit_command();
        runtime.wait_for_interop_submission(camera_handle, "denoise toggle");
        if (denoise) {
            // Allocate and compile only the denoiser on its first use. Retain
            // these resources when disabled so subsequent switches are cheap.
            // A denoiser's compute_GBuffer callback may be empty; no geometry recompile
            // is required when registering it after the renderer was prepared.
            prepare_enabled_denoiser_for_runtime_switch(*pipeline);
        }
        denoise_state = denoise;
        pipeline->invalidate();
    }
    if (runtime.mode != CameraVisionRenderMode::SSAT &&
        pipeline->frame_buffer()->enable_accumulation() != accumulation) {
        // Accumulation belongs to the active camera, independently of its
        // integrator and denoiser. Drain GPU readers before reallocating buffers.
        pipeline->commit_command();
        runtime.wait_for_interop_submission(camera_handle, "accumulation toggle");
        pipeline->frame_buffer()->set_enable_accumulation(accumulation);
        pipeline->frame_buffer()->auto_manage_accumulation_buffer(accumulation);
        pipeline->invalidate();
    }
    // Publish runtime feedback separately from the frame's camera values.
    if (deferred_feedback) *deferred_feedback = std::move(feedback);
    else publish_vision_camera_feedback(camera_handle, feedback);
    return true;
}

void OpticsSystem::publish_vision_camera_feedback(EntityId camera_handle,
                                                 const VisionCameraFeedback& feedback) {
    if (!feedback.frame && !feedback.restir_effective && !feedback.pt_effective &&
        !feedback.reblur_effective && !feedback.relax_effective && !feedback.reblur_contexts) return;
    auto camera = Corona::find_camera(camera_handle);
    if (!camera) return;
    if (feedback.frame) camera->vision_frame = *feedback.frame;
    if (feedback.restir_effective) camera->vision_restir_effective_settings = *feedback.restir_effective;
    if (feedback.restir_applied) camera->vision_restir_applied_settings = *feedback.restir_applied;
    if (feedback.pt_effective) camera->vision_pt_effective_settings = *feedback.pt_effective;
    if (feedback.reblur_effective) camera->vision_reblur_effective_settings = *feedback.reblur_effective;
    if (feedback.reblur_contexts) camera->vision_reblur_context_settings = *feedback.reblur_contexts;
    if (feedback.relax_effective) camera->vision_relax_effective_settings = *feedback.relax_effective;
}

OpticsSystem::VisionPipelineKey OpticsSystem::make_vision_pipeline_key(CameraVisionRenderMode mode) const {
    return VisionPipelineKey{mode};
}

std::shared_ptr<OpticsSystem::VisionSceneResource> OpticsSystem::get_or_create_vision_scene_resource() {
    if (!vision_scene_resource_) vision_scene_resource_ = std::make_shared<VisionSceneResource>();
    return vision_scene_resource_;
}

void OpticsSystem::release_unused_vision_scene_resources() {
    const bool in_use = std::any_of(vision_runtimes_.begin(), vision_runtimes_.end(),
        [&](const auto& entry) { return entry.second->scene_resource == vision_scene_resource_; });
    if (!in_use) vision_scene_resource_.reset();
}

OpticsSystem::VisionPipelineRuntime& OpticsSystem::get_or_create_runtime(
    const VisionPipelineKey& key) {
    auto [it, inserted] = vision_runtimes_.try_emplace(key);
    if (inserted || !it->second) {
        it->second = std::make_unique<VisionPipelineRuntime>();
        it->second->scene_resource = key.participating_media
            ? std::make_shared<VisionSceneResource>() : get_or_create_vision_scene_resource();
        it->second->mode = key.mode;
        it->second->participating_media = key.participating_media;
        it->second->authored_media = key.authored_media;
        CFW_LOG_INFO("OpticsSystem: created Vision runtime ({})",
                     describe_vision_pipeline_key(key));
    } else if (!it->second->scene_resource) {
        it->second->scene_resource = key.participating_media
            ? std::make_shared<VisionSceneResource>() : get_or_create_vision_scene_resource();
    }
    it->second->interop_executor = hardware_ ? &hardware_->executor : nullptr;
    return *it->second;
}



void OpticsSystem::evict_idle_vision_runtimes(uint64_t frame_index) {
    for (auto it = vision_runtimes_.begin(); it != vision_runtimes_.end();) {
        if (active_vision_runtime_key_ && *active_vision_runtime_key_ == it->first) {
            ++it;
            continue;
        }
        auto& runtime = it->second;
        if (!runtime ||
            frame_index <= runtime->last_used_frame + kVisionRuntimeIdleEvictFrames) {
            ++it;
            continue;
        }
        // An algorithm can be inactive while its viewport remains open. Keep
        // the current scene's compiled variants so switching back after a few
        // seconds does not turn into another scene import and shader compile.
        // Closed views and previous scenes still follow normal idle eviction.
        const bool has_open_view = std::any_of(
            runtime->view_denoise_states.begin(), runtime->view_denoise_states.end(),
            [](const auto& view) {
                auto camera = Corona::find_camera(view.first);
                return camera && bool(camera->window);
            });
        if (has_open_view) {
            ++it;
            continue;
        }
        CFW_LOG_INFO("OpticsSystem: evicting idle Vision runtime ({})",
                     describe_vision_pipeline_key(it->first));
        runtime->commit_and_clear_contexts();
        it = vision_runtimes_.erase(it);
    }
    release_unused_vision_scene_resources();
}

void OpticsSystem::activate_single_vision_runtime_key(const VisionPipelineKey& key) {
    if (active_vision_runtime_key_ && *active_vision_runtime_key_ == key) {
        (void)get_or_create_runtime(key);
        return;
    }

    for (auto it = vision_runtimes_.begin(); it != vision_runtimes_.end();) {
        if (it->first == key || it->first.participating_media) {
            ++it;
            continue;
        }
        if (it->second) {
            CFW_LOG_INFO("OpticsSystem: releasing inactive Vision runtime ({})",
                         describe_vision_pipeline_key(it->first));
            it->second->commit_and_clear_contexts();
        }
        it = vision_runtimes_.erase(it);
    }
    release_unused_vision_scene_resources();
    active_vision_runtime_key_ = key;
    (void)get_or_create_runtime(key);
    CFW_LOG_INFO("OpticsSystem: active Vision runtime key ({})",
                 describe_vision_pipeline_key(key));
}

OpticsSystem::VisionPipelineRuntime& OpticsSystem::active_vision_runtime() {
    if (!active_vision_runtime_key_) {
        active_vision_runtime_key_ = make_vision_pipeline_key(current_vision_render_mode_);
        CFW_LOG_INFO("OpticsSystem: active Vision runtime key ({})",
                     describe_vision_pipeline_key(*active_vision_runtime_key_));
    }
    return get_or_create_runtime(*active_vision_runtime_key_);
}

void OpticsSystem::clear_vision_runtimes() {
    if (!vision_runtimes_.empty()) {
        CFW_LOG_INFO("OpticsSystem: clearing {} Vision runtime(s)",
                     vision_runtimes_.size());
    }
    for (auto& [key, runtime] : vision_runtimes_) {
        if (runtime) {
            CFW_LOG_INFO("OpticsSystem: releasing Vision runtime ({})",
                         describe_vision_pipeline_key(key));
            runtime->commit_and_clear_contexts();
        }
    }
    vision_runtimes_.clear();
    vision_scene_resource_.reset();
    active_vision_runtime_key_.reset();
    vision_initialized_ = false;
}

void OpticsSystem::shutdown_vision_backend() {
    // Finish queued work before dropping the Vision resources. Horizon owns
    // the shared graphics device and keeps it alive for the remaining systems.
    clear_vision_runtimes();
    if (vision_device_) {
        CFW_LOG_INFO("OpticsSystem: releasing Vision GPU resources");
        auto& global = vision::Global::instance();
        global.set_pipeline(nullptr);
        vision::ImagePool::destroy_instance();
        // Material LUTs are process-global and outlive their scene bindless arrays.
        // Release their texture owners while the compute device is still valid.
        vision::MaterialLut::destroy_instance();
        vision_device_.reset();
        global.set_device(nullptr);
        CFW_LOG_INFO("OpticsSystem: Vision GPU resources released");
    }
    vision_initialized_ = false;
}

OpticsSystem::OpticsSystem() {
    // Useful for bounded validation and machines with limited cooling.
    const auto explicit_fps = env_u64("CORONA_OPTICS_MAX_FPS");
    const auto fps = explicit_fps.value_or(60);
    set_target_fps(static_cast<int>(std::clamp<std::uint64_t>(fps, 1, 240)));
    if (explicit_fps) {
        explicit_render_interval_ = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(1.0 / std::clamp<std::uint64_t>(fps, 1, 240)));
    }
}

OpticsSystem::~OpticsSystem() = default;

OpticsSystem::SurfaceRenderTarget& OpticsSystem::acquire_surface_target(WindowKey window,
                                                                        uint32_t width,
                                                                        uint32_t height,
                                                                        uint64_t frame_index) {
    width = std::max(width, 1u);
    height = std::max(height, 1u);

    auto& target = surface_targets_[window];

    // Allocate one ImageStorage slot when this surface first needs an output.
    if (target.image_handle == 0) {
        target.image_handle = Corona::Ecs::create_image_entity(Corona::Ecs::CreateImagePayload{});
        target.published_image = Detail::PublishedImage(target.image_handle);
        // Clear any image and GPU receipts retained from a previous allocation.
        if (auto accessor =
                Corona::SharedDataHub::instance().image_write(target.image_handle)) {
            *accessor = ImageDevice{};
        }
    }

    // Recreate this surface's output image when its resolution changes.
    if (!target.final_output ||
        target.width != width || target.height != height) {
        if (target.image_handle != 0) {
            if (auto image_device =
                    Corona::SharedDataHub::instance().image_write(target.image_handle)) {
                if (image_device->submit_receipt.serial) hardware_->executor.wait_idle(image_device->submit_receipt);
                if (image_device->consumed_receipt.serial != 0) {
                    hardware_->executor.wait_idle(image_device->consumed_receipt);
                }
            }
        }
        if (hardware_->last_receipt.serial != 0) {
            hardware_->executor.wait_idle(hardware_->last_receipt);
        }
        target.final_output =
            HardwareImage(width, height, HardwareImage::Format::RGBA16_FLOAT, HardwareImage::Usage::SampledStorageImage);
        target.width = width;
        target.height = height;
    }

    target.last_used_frame = frame_index;
    return target;
}

OpticsSystem::SurfaceRenderTarget& OpticsSystem::acquire_offscreen_screenshot_target(
    EntityId camera_handle,
    uint32_t width,
    uint32_t height,
    uint64_t frame_index) {
    width = std::max(width, 1u);
    height = std::max(height, 1u);

    auto& target = offscreen_screenshot_targets_[camera_handle];
    if (!target.final_output ||
        target.width != width || target.height != height) {
        if (hardware_->last_receipt.serial != 0) {
            hardware_->executor.wait_idle(hardware_->last_receipt);
        }
        target.final_output =
            HardwareImage(width, height, HardwareImage::Format::RGBA16_FLOAT, HardwareImage::Usage::SampledStorageImage);
        target.width = width;
        target.height = height;
    }

    target.last_used_frame = frame_index;
    return target;
}

void OpticsSystem::evict_idle_surface_targets(uint64_t frame_index) {
    for (auto it = surface_targets_.begin(); it != surface_targets_.end();) {
        const auto& target = it->second;
        const bool idle =
            frame_index > target.last_used_frame &&
            (frame_index - target.last_used_frame) > kSurfaceTargetIdleEvictFrames;
        if (idle) {
            if (target.image_handle != 0) {
                release_surface_target(it->second);
            }
            it = surface_targets_.erase(it);
        } else {
            ++it;
        }
    }
}

void OpticsSystem::release_surface_target(SurfaceRenderTarget& target) {
    if (target.image_handle == 0) {
        return;
    }
    // Invalidate cached Display layers and snapshots before waiting. An entered
    // frame keeps its image access until its final consumed receipt is written.
    if (target.bound_window) {
        (void)PresentationEvents::instance().submit(LayerBindingChanged{
            target.bound_window, LayerId::First, ++binding_revision_, {}});
        target.bound_window = {};
    }
    target.published_image.retire().wait();
    auto& storage = Corona::SharedDataHub::instance();
    {
        auto image = storage.image_write(target.image_handle);
        if (image->submit_receipt.serial != 0) {
            hardware_->executor.wait_idle(image->submit_receipt);
        }
        if (image->consumed_receipt.serial != 0) {
            hardware_->executor.wait_idle(image->consumed_receipt);
        }
        *image = ImageDevice{};
    }
    Corona::Ecs::destroy_image_entity(target.image_handle);
    target.image_handle = 0;
    target.published_image = {};
}

void OpticsSystem::evict_idle_offscreen_screenshot_targets(uint64_t frame_index) {
    for (auto it = offscreen_screenshot_targets_.begin();
         it != offscreen_screenshot_targets_.end();) {
        const auto& target = it->second;
        const bool idle =
            frame_index > target.last_used_frame &&
            (frame_index - target.last_used_frame) > kSurfaceTargetIdleEvictFrames;
        if (idle) {
            it = offscreen_screenshot_targets_.erase(it);
        } else {
            ++it;
        }
    }
}

bool OpticsSystem::initialize(Kernel::ISystemContext* ctx) {
    (void)ctx;

    try {
        hardware_ = std::make_unique<Hardware>();
    } catch (const std::exception& error) {
        CFW_LOG_CRITICAL("OpticsSystem: Failed to initialize hardware resources: {}", error.what());
        return false;
    }

    subscribe_windows();
    return true;
}

bool OpticsSystem::set_camera_window(EntityId camera, WindowKey window) {
    if (!camera) return false;
    std::lock_guard lock(window_mutex_);
    if (window && !active_windows_.contains(window)) return false;
    CameraStateUpdateCommand command{};
    command.camera_handle = camera;
    command.fields = CameraStateUpdateField::Surface;
    command.window = window;
    SharedDataHub::instance().enqueue_camera_state_update(std::move(command));
    return true;
}

void OpticsSystem::window_opened(const WindowInfo& window) {
    std::lock_guard lock(window_mutex_);
    active_windows_.emplace(window.key, window.geometry);
    const auto& g = window.geometry;
    if (window.primary && g.pixel_width > 0 && g.pixel_height > 0)
        SharedDataHub::instance().set_default_surface(window.key, g.pixel_width, g.pixel_height);
}

void OpticsSystem::window_changed(const WindowInfo& window) {
    std::lock_guard lock(window_mutex_);
    auto it = active_windows_.find(window.key);
    if (it == active_windows_.end()) return;
    const auto& g = window.geometry;
    const auto old = std::exchange(it->second, g);
    if (window.primary && g.pixel_width > 0 && g.pixel_height > 0 &&
        (old.pixel_width != g.pixel_width || old.pixel_height != g.pixel_height))
        SharedDataHub::instance().set_default_surface(window.key, g.pixel_width, g.pixel_height);
}

void OpticsSystem::window_closing(WindowKey key, WindowClose&) {
    // Publication and close use the same gate. Rendering never borrows a
    // native handle, so the owner need not wait for the next simulation tick.
    std::lock_guard lock(window_mutex_);
    active_windows_.erase(key);
    SharedDataHub::instance().clear_default_surface(key);
}

void OpticsSystem::retire_closed_windows() {
    for (auto it = surface_targets_.begin(); it != surface_targets_.end();) {
        {
            std::lock_guard lock(window_mutex_);
            if (active_windows_.contains(it->first)) { ++it; continue; }
        }
        release_surface_target(it->second);
        it = surface_targets_.erase(it);
    }
}

void apply_pending_optics_updates() {
    auto& channel = Corona::OpticsCommandChannel::instance();
    auto commands = channel.begin_apply();
    if (commands.empty()) {
        return;
    }

    for (const auto& command : commands) {
        auto* device = Corona::find_optics(command.optics_handle);
        if (!device) {
            continue;
        }
        auto* visibility = Corona::find_visibility(command.optics_handle);
        if (!visibility) {
            continue;
        }
        Corona::apply_optics_update(*device, *visibility, command);
    }
}

void OpticsSystem::apply_camera_updates() {
    // Explicit viewport/state commands take precedence over default surface size.
    apply_pending_default_surface_camera_update();
    const auto state_updates = apply_pending_camera_state_updates();
    // Delayed target commands cannot restore a retired generation.
    {
        std::lock_guard lock(window_mutex_);
        for (const auto& scene : Corona::all_scenes())
            for (const auto handle : scene.camera_handles) {
                auto* camera = Corona::find_camera(handle);
                if (!camera || camera->follows_default_surface || !camera->window) continue;
                const auto it = active_windows_.find(camera->window);
                if (it == active_windows_.end()) {
                    camera->window = {};
                } else if (!camera->viewport_rect_active && it->second.drawable()) {
                    camera->width = it->second.pixel_width;
                    camera->height = it->second.pixel_height;
                    camera->aspect = static_cast<float>(camera->width) / camera->height;
                }
            }
    }
    apply_pending_camera_moves();
    apply_pending_camera_releases();
    SharedDataHub::instance().publish_camera_snapshot();
    acknowledge_camera_state_updates(state_updates);
}

void OpticsSystem::update() {
    retire_closed_windows();
    // The tick boundary already applied global environment updates. Optics scalar commands are
    // consumed here, before this node starts any render work for the tick.
    apply_pending_optics_updates();
    // Visibility/material getters must retain consumed values even when the
    // render cap below skips GPU work for this tick.
    Corona::publish_optics_snapshot();

    // Event-driven wakes may bypass SystemBase's periodic wait. An explicitly
    // requested render cap must still bound GPU submissions during such bursts.
    const auto now = std::chrono::steady_clock::now();
    if (explicit_render_interval_ != std::chrono::steady_clock::duration{}) {
        if (now < next_render_update_) return;
        next_render_update_ = now + explicit_render_interval_;
    }
    // This thread owns the GPU submit path; when it blocks everything that waits
    // on it (Scene/geometry holders included) blocks too, silently.
    Corona::Diagnostics::PhaseScope update_phase{"Optics", "update"};
    update_phase.set("camera_commands");
    // Setters enqueue camera changes before publishing their screenshot request.
    // Promote requests first, then drain those changes. Requests arriving later
    // must wait for the next frame instead of capturing this frame's old state.
    begin_screenshot_frame();
    apply_camera_updates();

    static uint64_t frame_index = 0;

    ++frame_index;

    update_phase.set("render_dispatch");
    optics_pipeline(frame_index);
}

OpticsSystem::RenderFramePlan OpticsSystem::build_render_frame_plan() {
    RenderFramePlan plan;
    std::unordered_set<std::uintptr_t> scheduled;
    auto scenes = Corona::all_scenes();
    for (auto scene_it = scenes.begin(); scene_it != scenes.end(); ++scene_it) {
        const auto& scene = *scene_it;
        if (!scene.enabled) continue;
        // 场景句柄直接来自实体句柄（entt 里引用地址不是实体 ID）。
        const auto scene_handle = scene_it.id();
        for (const auto handle : scene.camera_handles) {
            auto camera = Corona::find_camera(handle);
            if (!camera) continue;
            plan.has_cameras = true;
            if (!camera->window && !has_pending_screenshot(handle)) continue;
            if (!scheduled.insert(handle).second) continue;
            plan.views.push_back({scene_handle, handle, camera->vision_render_mode, camera_uses_vision_media(*camera)});
        }
    }
    return plan;
}

std::optional<OpticsSystem::LockedRenderView> OpticsSystem::lock_render_view(
    const RenderView& view) {
    // Scene structure stays locked, while camera values are copied under a
    // short read lock. UI presentation and input must not wait for a GPU frame.
    auto scene = Corona::find_scene(view.scene_handle);
    if (!scene || !scene->enabled ||
        std::find(scene->camera_handles.begin(), scene->camera_handles.end(), view.camera_handle) ==
            scene->camera_handles.end()) return std::nullopt;
    auto camera = Corona::find_camera(view.camera_handle);
    if (!camera ||
        (!camera->window && !has_pending_screenshot(view.camera_handle))) return std::nullopt;
    return LockedRenderView{scene, *camera};
}

void OpticsSystem::optics_pipeline(uint64_t frame_index) {
    fail_expired_pending_screenshots();
    fail_unrenderable_pending_screenshots();

    // Schedule each handle only once. Scene/assets stay in storage under locks;
    // only small camera/environment values are copied for a coherent frame.
    const auto plan = build_render_frame_plan();
    // Inactive allocations can stay cached, but a detached camera must not
    // leave its last frame on a live window until the idle eviction timeout.
    for (auto& [key, target] : surface_targets_) {
        if (!target.bound_window) continue;
        const auto routed = std::any_of(plan.views.begin(), plan.views.end(), [&](const auto& view) {
            const auto* camera = Corona::find_camera(view.camera_handle);
            return camera && camera->window == key;
        });
        if (routed) continue;
        (void)PresentationEvents::instance().submit(LayerBindingChanged{
            key, LayerId::First, ++binding_revision_, {}});
        target.bound_window = {};
    }
    if (env_flag_enabled("CORONA_OPTICS_MEASURE_RENDER_TIME")) {
        CFW_LOG_INFO("OpticsFrameRoutes frame={} vision_views={}", frame_index, plan.views.size());
    }
    if (!plan.views.empty()) {
        // Scene synchronization and lazy first-frame passes compile together.
        ocarina::ShaderCompilationBatch shader_batch;
        if (!vision_initialized_ && std::chrono::steady_clock::now() >= next_vision_init_attempt_ &&
            !init_vision_lazy()) {
            next_vision_init_attempt_ = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        }
        if (vision_initialized_) {
            run_vision_frame(frame_index, plan.views);
        } else {
            for (const auto& view : plan.views) fail_pending_screenshots(view.camera_handle);
        }
    } else if (vision_initialized_) {
        // Keep on-demand capture resources until the next requested capture.
        if (!plan.has_cameras && active_vision_runtime_key_) {
            clear_vision_runtimes();
        } else {
            evict_idle_vision_runtimes(frame_index);
        }
    }
    evict_idle_surface_targets(frame_index);
    evict_idle_offscreen_screenshot_targets(frame_index);
}

void OpticsSystem::drain_screenshot_commands() {
    auto commands = Corona::OpticsScreenshotCommandChannel::instance().commands().drain();
    for (auto& command : commands) {
        if (command.camera_handle == 0 || command.file_path.empty() ||
            !Corona::find_camera(command.camera_handle)) {
            if (command.reply) {
                command.reply->complete(false);
            }
            continue;
        }
        const auto expires_at =
            command.deadline == std::chrono::steady_clock::time_point{}
                ? std::chrono::steady_clock::now() + kScreenshotRequestTimeout : command.deadline;
        std::lock_guard<std::mutex> lock(screenshot_mutex_);
        const auto conflicting_capture = [&](const PendingScreenshot& request) {
            return command.render_frames != 0 && request.render_frames != 0 &&
                   request.camera_handle == command.camera_handle;
        };
        if (std::any_of(incoming_screenshots_.begin(), incoming_screenshots_.end(), conflicting_capture) ||
            std::any_of(pending_screenshots_.begin(), pending_screenshots_.end(), conflicting_capture)) {
            if (command.reply) command.reply->complete(false);
            continue;
        }
        incoming_screenshots_.push_back(
            {command.camera_handle,
             command.file_path,
             command.reply,
             expires_at, command.render_frames, command.warmup_frames, command.timings_path,
             command.required_transform_sequence});
    }
}

void OpticsSystem::begin_screenshot_frame() {
    // The DAG consumed this frame's transforms before simulation. Requests for
    // later edits stay incoming, with their original deadline and cancellation.
    drain_screenshot_commands();
    const auto cutoff = SharedDataHub::instance().transform_progress().applied();
    std::lock_guard<std::mutex> lock(screenshot_mutex_);
    const auto ready_end = std::stable_partition(
        incoming_screenshots_.begin(), incoming_screenshots_.end(),
        [cutoff](const auto& request) { return request.required_transform_sequence <= cutoff; });
    pending_screenshots_.insert(pending_screenshots_.end(),
                                std::make_move_iterator(incoming_screenshots_.begin()),
                                std::make_move_iterator(ready_end));
    incoming_screenshots_.erase(incoming_screenshots_.begin(), ready_end);
}

bool OpticsSystem::has_pending_screenshot(EntityId camera_handle) {
    std::lock_guard<std::mutex> lock(screenshot_mutex_);
    return std::any_of(pending_screenshots_.begin(), pending_screenshots_.end(),
                       [camera_handle](const PendingScreenshot& req) {
                           return req.camera_handle == camera_handle;
                       });
}

void OpticsSystem::fail_pending_screenshots(EntityId camera_handle) {
    std::vector<PendingScreenshot> matched;
    {
        std::lock_guard<std::mutex> lock(screenshot_mutex_);
        for (auto* queue : {&pending_screenshots_, &incoming_screenshots_}) {
            auto it = std::remove_if(queue->begin(), queue->end(),
                                    [camera_handle, &matched](PendingScreenshot& req) {
                                        if (camera_handle != 0 && req.camera_handle != camera_handle) {
                                            return false;
                                        }
                                        matched.push_back(std::move(req));
                                        return true;
                                    });
            queue->erase(it, queue->end());
        }
    }

    for (auto& req : matched) {
        if (req.reply) {
            req.reply->complete(false);
        }
    }
}

void OpticsSystem::fail_expired_pending_screenshots() {
    std::vector<PendingScreenshot> expired;
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(screenshot_mutex_);
        for (auto* queue : {&pending_screenshots_, &incoming_screenshots_}) {
            auto it = std::remove_if(queue->begin(), queue->end(),
                                    [now, &expired](PendingScreenshot& req) {
                                        if (req.expires_at == std::chrono::steady_clock::time_point{} ||
                                            req.expires_at > now) {
                                            return false;
                                        }
                                        expired.push_back(std::move(req));
                                        return true;
                                    });
            queue->erase(it, queue->end());
        }
    }

    for (auto& req : expired) {
        CFW_LOG_WARNING("OpticsSystem: dropping expired screenshot request for camera {}: {}",
                        req.camera_handle, req.file_path);
        if (req.reply) {
            req.reply->complete(false);
        }
    }
}

void OpticsSystem::fail_unrenderable_pending_screenshots() {
    std::vector<std::uintptr_t> pending_handles;
    {
        std::lock_guard<std::mutex> lock(screenshot_mutex_);
        pending_handles.reserve(pending_screenshots_.size() + incoming_screenshots_.size());
        for (const auto* queue : {&pending_screenshots_, &incoming_screenshots_}) {
            for (const auto& req : *queue) {
                if (std::find(pending_handles.begin(), pending_handles.end(), req.camera_handle) ==
                    pending_handles.end()) {
                    pending_handles.push_back(req.camera_handle);
                }
            }
        }
    }

    for (const auto camera_handle : pending_handles) {
        if (!Corona::find_camera(camera_handle)) {
            fail_pending_screenshots(camera_handle);
            continue;
        }

        bool in_enabled_scene = false;
        bool in_any_scene = false;
        for (const auto& scene : Corona::all_scenes()) {
            if (std::find(scene.camera_handles.begin(), scene.camera_handles.end(), camera_handle) ==
                scene.camera_handles.end()) {
                continue;
            }
            in_any_scene = true;
            if (scene.enabled) {
                in_enabled_scene = true;
                break;
            }
        }
        if (!in_any_scene || !in_enabled_scene) {
            fail_pending_screenshots(camera_handle);
        }
    }
}

void OpticsSystem::process_pending_screenshots(EntityId camera_handle,
                                               HardwareImage& render_target,
                                               uint32_t w, uint32_t h) {
    std::vector<PendingScreenshot> matched;
    {
        std::lock_guard<std::mutex> lock(screenshot_mutex_);
        auto write_it = pending_screenshots_.begin();
        for (auto read_it = pending_screenshots_.begin(); read_it != pending_screenshots_.end(); ++read_it) {
            if (read_it->camera_handle == camera_handle) {
                matched.push_back(std::move(*read_it));
            } else {
                if (write_it != read_it) {
                    *write_it = std::move(*read_it);
                }
                ++write_it;
            }
        }
        pending_screenshots_.erase(write_it, pending_screenshots_.end());
    }

    if (matched.empty()) {
        return;
    }

    if (w == 0 || h == 0) {
        CFW_LOG_WARNING("OpticsSystem: Cannot take screenshot - zero render dimensions");
        for (auto& req : matched) {
            if (req.reply) req.reply->complete(false);
        }
        return;
    }

    std::vector<std::uint32_t> pixels;
    bool read_ok = false;
    try {
        const uint64_t pixel_count = static_cast<uint64_t>(w) * h;
        // Capture-only staging: four bytes per pixel, never a persistent image.
        if (pixel_count > UINT32_MAX) throw std::length_error("Screenshot exceeds Horizon element count");
        HardwareBuffer staging(static_cast<uint32_t>(pixel_count), sizeof(uint32_t), HardwareBuffer::Usage::StorageBuffer);
        // Reuse the pipeline: destroying a temporary Horizon pipeline invokes
        // vkDeviceWaitIdle while the display thread may be submitting work.
        const Gpu::Stages::ReadbackPush params{.width = w, .height = h};
        HardwareExecutor capture;
        hardware_->last_receipt.wait_on(capture);
        capture << hardware_->screenshot_readback.dispatch(
            Gpu::Stages::groups8x8(w, h), Gpu::Stages::parameterBytes(params),
            Gpu::Stages::bindReadback(render_target, staging));
        capture.commit().wait();
        pixels.resize(static_cast<std::size_t>(pixel_count));
        read_ok = staging.copyToData(std::span(pixels));
    } catch (const std::exception& error) {
        CFW_LOG_ERROR("OpticsSystem: Screenshot readback failed: {}", error.what());
    }
    for (auto& req : matched) {
        bool saved = false;
        if (read_ok && std::chrono::steady_clock::now() < req.expires_at) {
            try {
                auto path = std::filesystem::u8path(req.file_path);
                if (!path.parent_path().empty()) {
                    std::filesystem::create_directories(path.parent_path());
                }
                Resource::Image screenshot(path);
                screenshot.set_data(reinterpret_cast<unsigned char*>(pixels.data()), w, h, 4);
                Resource::ImageParser parser;
                saved = parser.export_to(screenshot, path);
            } catch (const std::exception& error) {
                CFW_LOG_ERROR("OpticsSystem: Screenshot export failed: {}", error.what());
            }
        }
        if (req.reply) req.reply->complete(saved);
    }
}

void OpticsSystem::shutdown() {
    unsubscribe_windows();
    for (const auto& [key, _] : active_windows_) SharedDataHub::instance().clear_default_surface(key);
    active_windows_.clear();
    fail_pending_screenshots(0);

    // Retire per-surface publications before releasing their storage and GPU images.
    for (auto& [surface, target] : surface_targets_) {
        release_surface_target(target);
    }
    surface_targets_.clear();
    offscreen_screenshot_targets_.clear();
    shutdown_vision_backend();
    hardware_.reset();

}

std::size_t OpticsSystem::compute_vision_scene_signature(const SceneDevice* locked_scene,
                                                        const VisionPipelineRuntime* runtime,
                                                        bool use_bound_materials,
                                                        bool* imports_pending) const {
    if (imports_pending) *imports_pending = false;
    // Lightweight per-frame change detector. Traverses the same hierarchy as
    // build_vision_geometry (enabled scene �� actor �� profile �� optics �� geometry)
    // and folds the topology/transform/material-relevant fields into one hash.
    // Any meaningful change to imported/removed geometry, transforms, material
    // params or per-mesh color flips this signature, triggering a rebuild.
    std::size_t sig = 0;
    auto mix = [&sig](std::size_t v) {
        // 64-bit hash_combine (boost-style golden ratio constant).
        sig ^= v + 0x9e3779b97f4a7c15ULL + (sig << 6) + (sig >> 2);
    };
    auto mix_float = [&mix](float f) {
        // Hash the raw bit pattern so small value changes are detected.
        std::uint32_t bits = 0;
        static_assert(sizeof(bits) == sizeof(f), "float must be 32-bit");
        std::memcpy(&bits, &f, sizeof(bits));
        mix(static_cast<std::size_t>(bits));
    };

    auto& hub = SharedDataHub::instance();
    auto geom_storage = Corona::Ecs::all_components<Corona::GeometryDevice>();

    const auto mix_scene = [&](const SceneDevice& scene_dev) {
        if (!scene_dev.enabled) return;
        mix(scene_dev.authored_media_revision);
        mix(reinterpret_cast<std::size_t>(scene_dev.authored_media.get()));
        for (auto actor_handle : scene_dev.actor_handles) {
            auto actor = Corona::find_actor(actor_handle);
            const auto* actor_profiles = Corona::find_profiles(actor_handle);
            if (!actor) continue;
            mix(static_cast<std::size_t>(actor_handle));
            for (auto profile_handle : actor_profiles->handles) {
                auto profile = Corona::find_profile(profile_handle);
                if (!profile || profile->optics_handle == 0) continue;

                auto optics = Corona::find_optics(profile->optics_handle);
                if (!optics) continue;

                // A published, maskable actor keeps its instance slots even when hidden.
                // Initially hidden actors still need a complete build on first show.
                mix(profile->optics_handle);
                const auto* optics_visibility =
                    Corona::find_visibility(profile->optics_handle);
                const bool published = optics_visibility && (optics_visibility->visible ||
                    (runtime && runtime->maskable_optics.contains(profile->optics_handle)));
                mix(published ? 0x1u : 0x2u);
                if (!published) continue;

                // SDK materials are immutable snapshots and can share revision 0.
                mix(reinterpret_cast<std::size_t>(optics->principled.get()));
                mix(optics->principled ? optics->principled->revision : 0u);
                auto* overrides = optics->material_overrides.get();
                if (use_bound_materials && runtime) {
                    const auto it = runtime->material_bindings.find(profile->optics_handle);
                    if (it != runtime->material_bindings.end()) overrides = it->second.overrides.get();
                }
                mix(reinterpret_cast<std::size_t>(overrides));
                mix(reinterpret_cast<std::size_t>(optics->medium_interface.get()));
                mix_float(optics->metallic);
                mix_float(optics->roughness);
                mix_float(optics->subsurface);
                mix_float(optics->anisotropic);
                mix_float(optics->sheen);
                mix_float(optics->sheenTint);
                mix_float(optics->clearcoat);
                mix_float(optics->clearcoatGloss);

                auto geom = Corona::find_geometry(optics->geometry_handle);
                if (!geom) continue;
                mix(static_cast<std::size_t>(optics->geometry_handle));
                mix(static_cast<std::size_t>(geom->model_resource_handle));
                if (auto model = Corona::find_model_resource(geom->model_resource_handle)) {
                    mix(static_cast<std::size_t>(model->model_id));
                    // Refresh residency when Vision visits the model, once per scene traversal.
                    if (model->model_id) Resource::ResourceManager::get_instance().touch(model->model_id);
                }
                if (imports_pending && geom->gpu_build_state == GeometryDevice::GpuBuildState::PendingImport) {
                    *imports_pending = true;
                }
                mix(static_cast<std::size_t>(geom->gpu_build_state));
                mix(geom->mesh_handles.size());
                mix(geom->model_node_revision);
                mix(geom->model_node_overrides.size());
                for (const auto& override : geom->model_node_overrides) {
                    mix(override.node_index);
                    mix(std::hash<std::string>{}(override.node_path));
                    mix(override.visible ? (*override.visible ? 2u : 1u) : 0u);
                    for (const auto* property : {&override.position, &override.rotation, &override.scale}) {
                        mix(property->has_value());
                        if (*property) for (float value : **property) mix_float(value);
                    }
                }
                for (const auto& instance : geom->mesh_instances) {
                    mix(instance.mesh_index);
                    mix(instance.visible);
                    for (int column = 0; column < 4; ++column)
                        for (int row = 0; row < 4; ++row) mix_float(instance.transform[column][row]);
                }

                // Per-mesh material color (texture-color replacement detection).
                for (const auto& mesh_dev : geom->mesh_handles) {
                    mix_float(mesh_dev.materialColor[0]);
                    mix_float(mesh_dev.materialColor[1]);
                    mix_float(mesh_dev.materialColor[2]);
                    mix_float(mesh_dev.materialColor[3]);

                    // Mesh data readiness: for procedurally-generated geometry the
                    // vertex/index buffers are uploaded asynchronously, so the
                    // element count flips 0 -> N once the GPU upload completes.
                    // Folding it into the signature makes that transition trigger
                    // one more rebuild even though no logical field changed.
                    const auto& vbuf = mesh_dev.vertexBuffer
                                           ? mesh_dev.vertexBuffer
                                           : mesh_dev.vertexStorageBuffer;
                    // A mesh slot may be visible one tick before its first
                    // buffer is published. Empty handles have no metadata.
                    mix(mesh_dev.deferred_draw ? mesh_dev.vertex_count :
                        vbuf ? static_cast<std::size_t>(vbuf.getElementCount()) : 0u);
                }

                // The per-frame instance upload handles matrix changes. A different
                // source entity still requires rebuilding its logical binding.
                mix(static_cast<std::size_t>(geom->transform_handle));
            }
        }
    };
    if (locked_scene) {
        mix_scene(*locked_scene);
    } else {
        for (const auto& scene : Corona::all_scenes()) {
            mix_scene(scene);
        }
    }
    return sig;
}

namespace {
// Only a nonempty, opaque scene with the same ordered registry objects
// can keep the compiled programs. Do not retain materials here: the scene
// registry uses the last strong reference to retire unused entries.
struct PublishedShading {
    std::vector<std::weak_ptr<::vision::Material>> materials;
    std::vector<::vision::TLight> lights;

    void capture(::vision::Scene& scene) {
        if (scene.process_mediums() || scene.instances().empty() ||
            scene.geometry().accel().mesh_num() != scene.instances().size()) return;
        for (const auto& material : scene.materials()) {
            if (material->parameters().alpha_masked) return;
        }
        materials.assign(scene.materials().begin(), scene.materials().end());
        const auto& current = scene.light_manager().lights();
        lights.assign(current.begin(), current.end());
    }

    bool matches(::vision::Scene& scene) const {
        if (materials.empty() || scene.instances().empty() || scene.process_mediums()) return false;
        const auto& current = scene.light_manager().lights();
        return std::equal(materials.begin(), materials.end(), scene.materials().begin(), scene.materials().end(),
                          [](const auto& old, const auto& next) { return old.lock() == next; }) &&
               std::equal(lights.begin(), lights.end(), current.begin(), current.end(),
                          [](const auto& old, const auto& next) { return old.get() == next.get(); });
    }
};
}  // namespace

Vision::VisionBuildResult OpticsSystem::rebuild_vision_scene(VisionPipelineRuntime& runtime) {
    ocarina::switch_profile::Scope profile{"geometry.rebuild", "geometry"};
    Vision::VisionBuildResult result;
    auto& pipeline = runtime.pipeline;
    if (!pipeline) return result;
    try {
        pipeline->activate_global_context();
        runtime.wait_for_geometry_users();
        pipeline->activate_view_context(0u);
        auto& scene = pipeline->scene();
        PublishedShading published;
        if (runtime.engine_geometry_available && !runtime.authored_media && pipeline->device().software_trace() &&
            ocarina::detail::software_clipmap_enabled())
            published.capture(scene);
        result = Vision::build_vision_geometry(scene, runtime.authored_media.get(),
                                               runtime.engine_geometry_available ? &runtime.material_bindings : nullptr);
        if (!result.complete()) return result;
        if (!runtime.standard_materials.empty()) {
            runtime.standard_materials.clear();
            scene.material_registry().remove_unused_elements();
        }
        runtime.standard_materials = Vision::prepare_standard_materials(scene);
        if (runtime.scene_resource && !result.materials_only) {
            sync_logical_instances_from_pipeline_scene(*runtime.scene_resource, scene);
        }

        const auto env = engine_vision_environment();
        const auto lighting = Vision::make_vision_lighting_state(env);
        const bool geometry_only = !result.materials_only && runtime.engine_lighting == lighting && published.matches(scene);
        if (geometry_only) {
            // The material and light data are still live. Mesh and instance
            // buffers are replaced in their registered bindless slots, and
            // GeometryAccel publishes behind the same captured scene slot.
            scene.register_instance_meshes();
            scene.tidy_up();
            scene.fill_instances();
        } else {
            Vision::setup_vision_lights(*pipeline, env);
            runtime.engine_lighting = lighting;
            scene.prepare();
        }
        const bool publish_poses = geometry_only && !result.skinned_meshes.empty();
        if (result.materials_only) {
            // Material and light indices are finalized by prepare(). Refresh
            // their instance bindings without replacing any mesh or AS storage.
            scene.update_geometry_instances();
            scene.geometry().data()->upload_instances(pipeline->stream());
            pipeline->refresh_world_bounds_dependents(true);
        } else {
            if (runtime.scene_resource) runtime.scene_resource->mark_transforms_changed();
            if (publish_poses) {
                ocarina::switch_profile::Scope prepare{"geometry.prepare", "geometry"};
                // Bind-pose bounds can be far outside the actual scene. Let
                // the bridge consume any existing poses and publish the final
                // group bounds before refreshing infinite lighting, once.
                auto& geometry = scene.geometry();
                scene.update_geometry_instances();
                geometry.reset_device_buffer();
                // Defer uploads until the bridge knows which vertices
                // already have completed poses on the device.
            } else {
                pipeline->prepare_geometry(!geometry_only);
            }
        }
        // Keep the old bridge alive until its unchanged output targets have
        // been matched to the new layout. Only the same scene can reuse them.
        auto previous = publish_poses && runtime.skinning_ready ? std::move(runtime.skinning) : nullptr;
        runtime.bind_dynamic_geometry(result);
        if (publish_poses) {
            runtime.skinning->sync_geometry(*pipeline, false, false, true, previous.get());
        }
        if (geometry_only) {
            pipeline->invalidate_view_context(0u);
            pipeline->invalidate_all_view_contexts();
        }
        if (runtime.scene_resource && !result.materials_only) {
            runtime.scene_resource->mark_scene_gpu_transforms_uploaded();
            runtime.scene_gpu_transform_version =
                runtime.scene_resource->logical_transform_version;
        }
    } catch (const std::exception& e) {
        runtime.engine_geometry_available = false;
        ++result.invalid_data;
        CFW_LOG_ERROR("OpticsSystem: Vision scene rebuild failed: {}", e.what());
    }
    return result;
}

void OpticsSystem::sync_vision_dynamic_scene(VisionPipelineRuntime& runtime) {
    sync_vision_scene_topology(runtime);
    if (!runtime.skinning || !runtime.engine_geometry_available) return;
    try {
        runtime.transforms_pending |= Vision::apply_vision_instance_transforms(runtime.pipeline->scene(),
                                                                               runtime.instance_transforms,
                                                                               runtime.visibility_pending);
        runtime.skinning->update(*runtime.pipeline, runtime.transforms_pending, runtime.visibility_pending);
        runtime.transforms_pending = false;
        runtime.visibility_pending = false;
        runtime.skinning_ready = true;
    } catch (const std::exception& e) {
        if (runtime.skinning_ready) CFW_LOG_ERROR("Vision skinned geometry update failed: {}", e.what());
        runtime.skinning_ready = false;
    }
}

void OpticsSystem::sync_vision_scene_topology(VisionPipelineRuntime& runtime) {
    if (!vision_initialized_) return;
    bool imports_pending = false;
    const std::size_t sig = compute_vision_scene_signature(nullptr, &runtime, false,
        runtime.waiting_for_initial_imports ? &imports_pending : nullptr);
    const bool revision_changed = sig != runtime.pending_signature;
    if (revision_changed) {
        // Substitute the published overrides only on a dirty frame. A simultaneous
        // geometry, medium or material graph edit must still take the rebuild path.
        if (runtime.engine_geometry_available && sig != runtime.applied_signature &&
            compute_vision_scene_signature(nullptr, &runtime, true) == runtime.applied_signature) {
            try {
                auto& pipeline = *runtime.pipeline;
                runtime.wait_for_geometry_users();
                pipeline.activate_view_context(0u);
                if (Vision::try_update_vision_materials(pipeline.scene(), runtime.material_bindings)) {
                    pipeline.invalidate();
                    pipeline.invalidate_all_view_contexts();
                    runtime.applied_signature = runtime.pending_signature = sig;
                    runtime.engine_geometry_ready = compute_vision_scene_signature(nullptr, &runtime) == sig;
                    runtime.geometry_debounce.reset();
                    runtime.rebuild_retries = 0;
                    runtime.next_geometry_retry = {};
                    CFW_LOG_INFO("Vision bridge synchronized: material parameters updated");
                    return;
                }
            } catch (const std::exception& e) {
                runtime.engine_geometry_available = false;
                CFW_LOG_ERROR("Vision material update failed, rebuilding scene: {}", e.what());
            }
        }
        runtime.pending_signature = sig;
        runtime.rebuild_retries = 0;
        runtime.engine_geometry_ready = false;
        runtime.next_geometry_retry = {};
    }
    if (runtime.engine_geometry_ready && sig == runtime.applied_signature) {
        runtime.geometry_debounce.reset();
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    // A batch can expose the camera before its CPU imports finish. Raster uploads
    // keep changing the signature even when Vision can already use every mesh.
    // Trigger one early attempt, retaining the complete-snapshot check below.
    const bool first_imports_ready = runtime.waiting_for_initial_imports && !imports_pending;
    if (!first_imports_ready &&
        (now < runtime.next_geometry_retry || !runtime.geometry_debounce.poll(revision_changed, now))) return;
    if (first_imports_ready) runtime.waiting_for_initial_imports = false;
    runtime.geometry_debounce.reset();
    // Staging drops hidden actors. Snapshot the membership it will actually
    // publish, even if the previous runtime retained hidden slots.
    const auto build_signature = compute_vision_scene_signature();
    const auto result = rebuild_vision_scene(runtime);
    if (result.complete()) {
        runtime.waiting_for_initial_imports = false;
        runtime.applied_signature = build_signature;
        runtime.pending_signature = build_signature;
        runtime.rebuild_retries = 0;
        runtime.engine_geometry_available = true;
        // Edits during CPU staging/GPU compilation still need a later snapshot.
        // Interactive views may display this complete snapshot; captures wait.
        runtime.engine_geometry_ready = compute_vision_scene_signature() == build_signature;
        CFW_LOG_INFO("Vision bridge synchronized: candidates={}, instances={}",
                     result.candidate_count, result.instance_count);
    } else {
        runtime.engine_geometry_ready = false;
        ++runtime.rebuild_retries;
        // Preserve the last complete scene; never accept a partial build as the
        // new baseline. Back off instead of recompiling indefinitely at frame rate.
        runtime.next_geometry_retry = now + std::chrono::seconds(
            runtime.rebuild_retries < kVisionRebuildMaxRetries ? 1 : 5);
        if (runtime.rebuild_retries == 1 || runtime.rebuild_retries == kVisionRebuildMaxRetries) {
            CFW_LOG_WARNING("Vision bridge waiting: candidates={}, pending={}, invalid={}; no partial frame published",
                            result.candidate_count, result.skipped_no_data, result.invalid_data);
        }
    }
}

bool OpticsSystem::sync_engine_vision_lighting(VisionPipelineRuntime& runtime, const EnvironmentDevice& env) {
    const auto lighting = Vision::make_vision_lighting_state(env);
    if (runtime.engine_lighting == lighting) return true;
    try {
        auto& pipeline = *runtime.pipeline;
        runtime.wait_for_geometry_users();
        pipeline.activate_view_context(0u);
        auto& scene = pipeline.scene();
        const bool supports_light_update = runtime.mode == CameraVisionRenderMode::PathTracing ||
                                           runtime.mode == CameraVisionRenderMode::ProgressivePathTracing ||
                                           runtime.mode == CameraVisionRenderMode::ReSTIR;
        if (supports_light_update && runtime.engine_lighting &&
            Vision::try_update_vision_lighting(pipeline, *runtime.engine_lighting, lighting)) {
            pipeline.invalidate();
            pipeline.invalidate_all_view_contexts();
        } else {
            Vision::setup_vision_lights(pipeline, env);
            scene.prepare();
            // Replacing sun/sky lights can reorder topology IDs used by hit
            // emission. Publish the rebound handles before compiling consumers
            // of the new light table; the geometry and BVHs are unchanged.
            scene.update_geometry_instances();
            scene.geometry().data()->upload_instances(pipeline.stream());
            pipeline.stream() << ocarina::synchronize() << ocarina::commit();
            pipeline.refresh_world_bounds_dependents(true);
        }
        runtime.engine_lighting = lighting;
        return true;
    } catch (const std::exception& e) {
        // A partial upload must be rebuilt even if the next request restores the old direction.
        runtime.engine_lighting.reset();
        CFW_LOG_ERROR("Vision environment synchronization failed: {}", e.what());
        return false;
    }
}




bool OpticsSystem::init_vision_lazy() {
    if (vision_initialized_) return true;
    try {
        const auto selection = select_visible_vision_render_mode(
            [this](auto camera) { return has_pending_screenshot(camera); });
        if (selection.has_visible_camera) current_vision_render_mode_ = selection.mode;
        // Keep the device across scene changes, but release it explicitly in
        // shutdown instead of relying on static destruction after process exit.
        if (!vision_device_) {
            vision_device_ = std::make_unique<ocarina::Device>();
            CFW_LOG_INFO("OpticsSystem: Vision shares the Horizon device, software trace={}",
                         vision_device_->software_trace());
        }
        vision::Global::instance().set_device(vision_device_.get());
        vision::Global::instance().set_scene_path(std::filesystem::current_path());

        const auto key = make_vision_pipeline_key(current_vision_render_mode_);
        auto& runtime = get_or_create_runtime(key);
        if (!initialize_engine_built_vision_runtime(runtime, key)) return false;
        activate_single_vision_runtime_key(key);
        vision_initialized_ = true;
        return true;
    } catch (const std::exception& e) {
        CFW_LOG_ERROR("OpticsSystem: Vision init failed: {}", e.what());
        return false;
    }
}

void OpticsSystem::run_vision_frame(uint64_t frame_index,
                                   const std::vector<RenderView>& views) {
    if (views.empty()) return;
    Corona::Diagnostics::PhaseScope vision_phase{"Optics", "vision:scene_sync"};

    auto cleanup_runtime_contexts =
        [&](VisionPipelineRuntime& runtime,
            const std::unordered_set<std::uintptr_t>& active_contexts) {
            auto& pipeline = runtime.pipeline;
            if (!pipeline) {
                return;
            }
            pipeline->activate_global_context();

            std::erase_if(runtime.incompatible_views, [&](const auto& entry) {
                return !active_contexts.contains(entry.first);
            });
            for (auto it = runtime.bridges.begin(); it != runtime.bridges.end();) {
                if (active_contexts.contains(it->first)) {
                    ++it;
                    continue;
                }
                const auto camera_handle = it->first;
                bool camera_exists = false;
                bool retain_bridge = false;
                if (auto camera = Corona::find_camera(
                        camera_handle)) {
                    camera_exists = true;
                    retain_bridge = bool(camera->window);
                }

                // ѡ��������������������ʾ������� surface ר��Ŀ�꣬�����ù�������ͼ��
                // A visible camera may switch back to this runtime at any time.
                // Keep its shared display buffer until the view closes or suspends.
                if (retain_bridge) {
                    if (!runtime.retained_contexts.contains(camera_handle)) {
                        pipeline->commit_command();
                        pipeline->invalidate_view_context(camera_handle);
                        runtime.retained_contexts.insert(camera_handle);
                    }
                    ++it;
                    continue;
                }

                pipeline->commit_command();
                runtime.wait_for_interop_submission(camera_handle, "inactive bridge release");
                it = runtime.bridges.erase(it);
                if (camera_exists) {
                    pipeline->invalidate_view_context(camera_handle);
                    runtime.retained_contexts.insert(camera_handle);
                } else {
                    pipeline->remove_view_context(camera_handle);
                    runtime.view_denoise_states.erase(camera_handle);
                    runtime.view_denoiser_types.erase(camera_handle);
                }
            }
            for (auto it = runtime.retained_contexts.begin();
                 it != runtime.retained_contexts.end();) {
                if (Corona::find_camera(*it) != nullptr) {
                    ++it;
                    continue;
                }
                pipeline->remove_view_context(*it);
                runtime.view_denoise_states.erase(*it);
                runtime.view_denoiser_types.erase(*it);
                it = runtime.retained_contexts.erase(it);
            }
            pipeline->activate_view_context(0u);
        };

    auto render_locked_vision_camera =
        [&](VisionPipelineRuntime& runtime,
            const RenderView& view,
            LockedRenderView& locked,
            std::unordered_set<std::uintptr_t>& active_contexts,
            VisionCameraFeedback& feedback, bool rendering_fallback,
            std::optional<std::string>& fallback_settings) {
            const bool profile_frame = env_flag_enabled("CORONA_VISION_FRAME_PROFILE");
            const auto profile_now = [&] {
                return profile_frame ? std::chrono::steady_clock::now()
                                     : std::chrono::steady_clock::time_point{};
            };
            const auto profile_ms = [](auto begin, auto end) {
                return std::chrono::duration<double, std::milli>(end - begin).count();
            };
            const auto profile_start = profile_now();
            const auto cam_handle = view.camera_handle;
            const auto& camera = locked.camera;
            const auto environment = vision_environment_for_scene(*locked.scene);
            const auto imported_media_count = locked.scene->authored_media
                ? locked.scene->authored_media->at("mediums").size() : 0u;
            auto& pipeline = runtime.pipeline;
            if (!pipeline) {
                return;
            }
            pipeline->activate_global_context();

            const bool screenshot_pending = has_pending_screenshot(cam_handle);
            if (!runtime.skinning_ready || !runtime.engine_geometry_available ||
                (screenshot_pending && !runtime.engine_geometry_ready)) return;
            active_contexts.insert(cam_handle);
            runtime.retained_contexts.erase(cam_handle);
            locked.scene = {};
            vision_phase.set("vision:lighting");
            if (!sync_engine_vision_lighting(runtime, environment)) return;
            try {
                const bool denoise = camera.vision_denoise ||
                    Vision::vision_render_mode_uses_denoise(runtime.mode);
                vision_phase.set("vision:view_prepare");
                const auto* input_buffer = pipeline->frame_buffer();
                // SSAT and light fields have their own pixel layout and resolve.
                const bool image_view = runtime.mode != CameraVisionRenderMode::SSAT &&
                                        input_buffer && input_buffer->impl_type() == "normal";
                const bool mob_fgsr = image_view && env_flag_enabled("CORONA_VISION_MOB_FGSR");
                const bool upscale = image_view && (camera.vision_super_resolution || mob_fgsr);
                const bool paired = image_view && (camera.vision_frame_generation || mob_fgsr) && camera.window &&
                                    !screenshot_pending && !camera.vision_accumulation;
                const auto render_width = upscale ? (camera.width + 1u) / 2u : camera.width;
                const auto render_height = upscale ? (camera.height + 1u) / 2u : camera.height;
                if (!prepare_vision_camera_view(runtime, cam_handle,
                                               render_width, render_height, denoise,
                                               camera.vision_accumulation, camera.vision_stable_planes, camera.vision_denoiser,
                                               camera.vision_reblur_settings, camera.vision_relax_settings, camera.vision_pt_settings,
                                               camera.vision_restir_settings, &feedback, imported_media_count)) {
                    return;
                }

                pipeline->renderer().integrator()->set_super_resolution_enabled(upscale);
                const auto incompatible = [&] {
                    const auto& integrator = pipeline->renderer().integrator();
                    const char* reason = integrator->render_incompatibility();
                    if (!reason) return false;
                    const bool screenshot = has_pending_screenshot(cam_handle);
                    const bool fallback = runtime.mode == CameraVisionRenderMode::ReSTIR &&
                        view.vision_mode == runtime.mode && camera.window &&
                        !screenshot &&
                        integrator->allows_path_tracing_fallback();
                    auto& last = runtime.incompatible_views[cam_handle];
                    if (screenshot || last.first != reason || last.second != fallback) {
                        if (fallback) {
                            CFW_LOG_WARNING("OpticsSystem: camera {} using path tracing for this viewport: {}", cam_handle, reason);
                        } else {
                            CFW_LOG_ERROR("OpticsSystem: camera {} cannot render the requested output: {}", cam_handle, reason);
                        }
                        last = {reason, fallback};
                    }
                    if (fallback) fallback_settings = camera.vision_restir_settings;
                    if (screenshot) fail_pending_screenshots(cam_handle);
                    return true;
                };
                if (incompatible()) return;

                auto& bridge = runtime.bridges[cam_handle];
                if (!bridge) {
                    bridge = std::make_unique<Vision::VisionZeroCopyBridge>();
                }
                // Keep failed bridges tracked for normal view cleanup. A resize,
                // scene reload or view recreation provides a fresh retry.
                if (bridge->failed()) {
                    return;
                }

                vision_phase.set("vision:camera_sync");
                const bool second_of_pair = paired && bridge->advance_paper_pair(camera, pipeline->frame_index());
                if (!second_of_pair) {
                    Vision::sync_vision_camera(*pipeline, camera, render_width, render_height);
                }
                vision_phase.set("vision:display");
                const auto render_start = profile_now();
                std::optional<PendingScreenshot> capture;
                {
                    std::lock_guard<std::mutex> lock(screenshot_mutex_);
                    const auto request = std::find_if(pending_screenshots_.begin(), pending_screenshots_.end(),
                        [&](const PendingScreenshot& request) {
                            return request.camera_handle == cam_handle && request.render_frames != 0;
                        });
                    if (request != pending_screenshots_.end()) capture = *request;
                }
                std::ofstream frame_timings, stage_timings;
                uint64_t capture_qpc_frequency = 0;
                const auto capture_profile_qpc = []() -> uint64_t {
#ifdef _WIN32
                    LARGE_INTEGER value{};
                    QueryPerformanceCounter(&value);
                    return static_cast<uint64_t>(value.QuadPart);
#else
                    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
                };
                if (capture) {
                    if (!capture->timings_path.empty()) {
                        frame_timings.open(std::filesystem::u8path(capture->timings_path));
                        if (!frame_timings) throw std::runtime_error("Cannot open screenshot timing CSV");
                        frame_timings << "frame,integrator_frame,render_including_denoise_ms,denoise_ms\n"
                                      << std::setprecision(12);
                        if (env_flag_enabled("VISION_STAGE_PROFILE") ||
                            env_flag_enabled("CORONA_VISION_CAPTURE_PROFILE")) {
                            const auto stage_path = std::filesystem::u8path(capture->timings_path).parent_path() / "stages.csv";
                            stage_timings.open(stage_path);
                            if (!stage_timings) throw std::runtime_error("Cannot open screenshot stage CSV");
#ifdef _WIN32
                            LARGE_INTEGER frequency{};
                            QueryPerformanceFrequency(&frequency);
                            capture_qpc_frequency = static_cast<uint64_t>(frequency.QuadPart);
#else
                            capture_qpc_frequency = 1000000000u;
#endif
                            stage_timings << "frame,integrator_frame,enabled,render_including_denoise_ms,denoise_ms,"
                                "gbuffer_ms,sampling_mask_ms,path_tracing_ms,stable_build_ms,stable_fill_ms,restir_di_ms,restir_gi_ms,"
                                "spatial_angular_ms,temporal_ms,combine_ms,postprocess_ms,render_final_ms,"
                                "frame_qpc_begin,frame_qpc_end,qpc_frequency\n" << std::setprecision(12);
                        }
                    }
                    pipeline->invalidate();
                }
                const auto render_frames = capture ? capture->render_frames : 1u;
                // BEGIN GI guide-reuse camera sequence parser
                struct DiagnosticCaptureCameraPose {
                    unsigned frame{};
                    std::array<float, 3> position{}, forward{}, world_up{};
                };
                const auto load_diagnostic_camera_sequence = [](const char* path, unsigned frame_count) {
                    std::ifstream input(std::filesystem::u8path(path));
                    if (!input) throw std::runtime_error("Cannot open GI guide-reuse camera sequence");
                    std::string row;
                    if (!std::getline(input, row)) throw std::runtime_error("Empty GI guide-reuse camera sequence");
                    if (!row.empty() && row.back() == '\r') row.pop_back();
                    if (row != "frame,pos_x,pos_y,pos_z,forward_x,forward_y,forward_z,up_x,up_y,up_z")
                        throw std::runtime_error("Invalid GI guide-reuse camera sequence header");
                    std::vector<DiagnosticCaptureCameraPose> poses;
                    while (std::getline(input, row)) {
                        if (!row.empty() && row.back() == '\r') row.pop_back();
                        if (row.empty()) continue;
                        if (std::count(row.begin(), row.end(), ',') != 9)
                            throw std::runtime_error("Invalid GI guide-reuse camera sequence column count");
                        std::istringstream fields(row);
                        std::string field;
                        std::getline(fields, field, ',');
                        if (field.empty() || !std::all_of(field.begin(), field.end(), [](char ch) { return ch >= '0' && ch <= '9'; }))
                            throw std::runtime_error("Invalid GI guide-reuse camera sequence frame");
                        const auto index = std::stoull(field);
                        if (index >= frame_count || (!poses.empty() && index <= poses.back().frame))
                            throw std::runtime_error("GI guide-reuse camera sequence frames must increase within the capture");
                        DiagnosticCaptureCameraPose pose;
                        pose.frame = static_cast<unsigned>(index);
                        std::array<float, 9> values{};
                        for (auto& value : values) {
                            std::getline(fields, field, ',');
                            std::istringstream number(field);
                            if (!(number >> value) || !std::isfinite(value))
                                throw std::runtime_error("Invalid GI guide-reuse camera sequence value");
                            number >> std::ws;
                            if (!number.eof()) throw std::runtime_error("Invalid GI guide-reuse camera sequence numeric suffix");
                        }
                        for (unsigned i = 0; i < 3; ++i) {
                            pose.position[i] = values[i];
                            pose.forward[i] = values[i + 3];
                            pose.world_up[i] = values[i + 6];
                        }
                        const auto& f = pose.forward;
                        const auto& u = pose.world_up;
                        const std::array<float, 3> cross{f[1] * u[2] - f[2] * u[1],
                            f[2] * u[0] - f[0] * u[2], f[0] * u[1] - f[1] * u[0]};
                        const auto cross2 = cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2];
                        if (!std::isfinite(cross2) || cross2 <= 1e-12f)
                            throw std::runtime_error("Degenerate GI guide-reuse camera sequence axes");
                        poses.push_back(pose);
                    }
                    if (!input.eof() || poses.empty()) throw std::runtime_error("Cannot read GI guide-reuse camera sequence");
                    return poses;
                };
                // END GI guide-reuse camera sequence parser
                std::vector<DiagnosticCaptureCameraPose> camera_sequence;
                std::ofstream camera_sequence_audit;
                auto sequence_camera = camera;
                size_t camera_sequence_index = 0;
                // The controlled diagnostic batch is192 frames. Its setup1 and
                // context-primer4 batches must not consume the same schedule.
                if (capture && render_frames == 192u) {
                    if (const char* path = std::getenv("VISION_GI_GUIDE_REUSE_CAMERA_SEQUENCE"); path && *path) {
                        camera_sequence = load_diagnostic_camera_sequence(path, render_frames);
                        const auto directory = std::filesystem::u8path(capture->timings_path.empty()
                            ? capture->file_path : capture->timings_path).parent_path();
                        camera_sequence_audit.open(directory / "camera-sequence-audit.csv");
                        if (!camera_sequence_audit) throw std::runtime_error("Cannot open GI guide-reuse camera sequence audit");
                        camera_sequence_audit << "frame,capture_frame,event,integrator_before_sync,integrator_before,integrator_after,"
                            "external_camera_revision,external_projection_revision,pos_x,pos_y,pos_z,forward_x,forward_y,forward_z,up_x,up_y,up_z\n"
                            << std::setprecision(std::numeric_limits<float>::max_digits10);
                    }
                }
                // Offline accumulation bypasses interaction/presentation pacing.
                // Only the final frame continues through the normal viewport
                // resolve and process_pending_screenshots below.
                for (unsigned frame = 1; frame <= render_frames; ++frame) {
                    if (second_of_pair && !capture) break;
                    if (capture && std::chrono::steady_clock::now() >= capture->expires_at) {
                        fail_pending_screenshots(cam_handle);
                        return;
                    }
                    const auto frame_qpc_begin = stage_timings.is_open() ? capture_profile_qpc() : 0u;
                    // display() advances the host's previous-camera matrices.
                    // Publish them before every offline subframe reprojects history.
                    const auto sequence_integrator_before_sync = pipeline->frame_index();
                    bool camera_sequence_event = false;
                    if (!camera_sequence.empty()) {
                        if (camera_sequence_index < camera_sequence.size() &&
                            camera_sequence[camera_sequence_index].frame == frame - 1u) {
                            const auto& pose = camera_sequence[camera_sequence_index++];
                            sequence_camera.position = ktm::fvec3{pose.position[0], pose.position[1], pose.position[2]};
                            sequence_camera.forward = ktm::fvec3{pose.forward[0], pose.forward[1], pose.forward[2]};
                            sequence_camera.world_up = ktm::fvec3{pose.world_up[0], pose.world_up[1], pose.world_up[2]};
                            camera_sequence_event = true;
                        }
                        // Pose-only synchronization preserves realtime history;
                        // projection, resolution and accumulation stay unchanged.
                        Vision::sync_vision_camera(*pipeline, sequence_camera, render_width, render_height);
                    }
                    const auto sequence_integrator_before = pipeline->frame_index();
                    pipeline->upload_data();
                    // The editor bridge applies its own display transform to linear HDR.
                    if (camera.window && !screenshot_pending && !std::getenv("VISION_EVAL_DEBUG_DIR")) {
                        pipeline->display_linear(1.0 / 60.0);
                    } else {
                        pipeline->display(1.0 / 60.0);
                    }
                    if (incompatible()) return;
                    runtime.incompatible_views.erase(cam_handle);
                    if (image_view) {
                        bridge->record_paper_frame(*pipeline, sequence_camera, environment, paired && !capture);
                    }
                    const auto frame_qpc_end = stage_timings.is_open() ? capture_profile_qpc() : 0u;
                    if (camera_sequence_audit.is_open()) {
                        if (sequence_integrator_before_sync != frame - 1u ||
                            sequence_integrator_before != frame - 1u || pipeline->frame_index() != frame)
                            throw std::runtime_error("GI guide-reuse camera sequence unexpectedly reset history");
                        const auto& sensor = pipeline->scene().sensor();
                        camera_sequence_audit << frame << ',' << frame - 1u << ',' << camera_sequence_event << ','
                            << sequence_integrator_before_sync << ',' << sequence_integrator_before << ',' << pipeline->frame_index() << ','
                            << sensor->external_camera_revision() << ',' << sensor->external_projection_revision() << ','
                            << sequence_camera.position.x << ',' << sequence_camera.position.y << ',' << sequence_camera.position.z << ','
                            << sequence_camera.forward.x << ',' << sequence_camera.forward.y << ',' << sequence_camera.forward.z << ','
                            << sequence_camera.world_up.x << ',' << sequence_camera.world_up.y << ',' << sequence_camera.world_up.z << '\n';
                    }
                    if (frame_timings.is_open()) {
                        frame_timings << frame << ',' << pipeline->frame_index() << ','
                                      << pipeline->cur_render_time() << ','
                                      << pipeline->renderer().integrator()->cur_denoise_time() << '\n';
                    }
                    if (stage_timings.is_open()) {
                        const auto& integrator = pipeline->renderer().integrator();
                        const auto& stages = integrator->cur_stage_profile();
                        stage_timings << frame << ',' << pipeline->frame_index() << ',' << stages.enabled << ','
                            << pipeline->cur_render_time() << ',' << integrator->cur_denoise_time() << ','
                            << stages.gbuffer_ms << ',' << stages.sampling_mask_ms << ',' << stages.path_tracing_ms << ','
                            << stages.stable_build_ms << ',' << stages.stable_fill_ms << ','
                            << stages.restir_di_ms << ',' << stages.restir_gi_ms << ','
                            << stages.spatial_angular_ms << ',' << stages.temporal_ms << ',' << stages.combine_ms << ','
                            << stages.postprocess_ms << ',' << stages.render_final_ms << ','
                            << frame_qpc_begin << ',' << frame_qpc_end << ',' << capture_qpc_frequency << '\n';
                    }
                }
                if (camera_sequence_audit.is_open()) {
                    camera_sequence_audit.flush();
                    if (!camera_sequence_audit) throw std::runtime_error("Cannot write GI guide-reuse camera sequence audit");
                }
                if (frame_timings.is_open()) {
                    frame_timings.flush();
                    if (!frame_timings) throw std::runtime_error("Cannot write screenshot timing CSV");
                }
                if (stage_timings.is_open()) {
                    stage_timings.flush();
                    if (!stage_timings) throw std::runtime_error("Cannot write screenshot stage CSV");
                }
                if (runtime.participating_media && capture) {
                    auto effective = pipeline->renderer().integrator()->settings();
                    add_vision_media_feedback(effective, imported_media_count,
                                              pipeline->scene().geometry().boundary_count(), true);
                    feedback.pt_effective = effective;
                }
                const auto render_end = profile_now();
                if (env_flag_enabled("CORONA_OPTICS_MEASURE_RENDER_TIME")) {
                    CFW_LOG_INFO("VisionRenderTiming camera={} extent={}x{} accumulated_frames={} render_ms={}",
                                 cam_handle, camera.width, camera.height,
                                 pipeline->renderer().integrator()->frame_index(),
                                 pipeline->cur_render_time());
                }

                auto* fb = pipeline->frame_buffer();
                const auto res = fb->resolution();
                const uint32_t w = image_view ? camera.width : res.x;
                const uint32_t h = image_view ? camera.height : res.y;

                // Finish the preceding resolve before reusing its resources.
                vision_phase.set("vision:interop");
                const auto reuse_start = profile_now();
                auto& interop = runtime.interop_submissions[cam_handle];
                if (interop.serial) pipeline->stream().wait(interop);
                const auto reuse_end = profile_now();

                const auto window = camera.window;
                auto& target = window
                    ? acquire_surface_target(window, w, h, frame_index)
                    : acquire_offscreen_screenshot_target(cam_handle, w, h, frame_index);
                auto writing = target.published_image.begin_overwrite(SharedDataHub::instance());
                if (window && (!writing || !writing->images())) return;
                if (writing) {
                    const auto& image = *writing->images();
                    // Another camera may have used this window since the last
                    // submission for cam_handle. Order writes on the allocation.
                    if (image.submit_receipt.serial && image.submit_receipt.serial != interop.serial)
                        pipeline->stream().wait(image.submit_receipt);
                    if (image.consumed_receipt.serial) pipeline->stream().wait(image.consumed_receipt);
                }

                const auto target_end = profile_now();
                const auto& display = environment.vision_display_profile;
                if (!bridge->render_display(*pipeline, target.final_output, environment.exposure,
                                            display ? &*display : nullptr)) return;
                const auto display_end = profile_now();
                feedback.frame = VisionFrameInfo{res.x, res.y, w, h, second_of_pair || bridge->has_pending_pair()};
                // The Vision resolve is the final GPU write for both capture and presentation.
                vision_phase.set("vision:publish");
                interop = bridge->ready();
                hardware_->last_receipt = interop;
                if (writing) writing->images()->submit_receipt = interop;

                if (runtime.participating_media && capture) {
                    // The screenshot response allows the caller to query these
                    // counters immediately, so publish before resolving it.
                    publish_vision_camera_feedback(cam_handle, feedback);
                }
                process_pending_screenshots(cam_handle, target.final_output, w, h);
                if (!window || !interop.serial) return;

                const auto viewport = camera_presentation(camera, target.width, target.height);
                std::unique_lock window_lock(window_mutex_);
                if (!active_windows_.contains(window)) return;
                auto& image = *writing->images();
                image.image = target.final_output;
                image.metadata = {frame_index, target.width, target.height,
                                  viewport.x, viewport.y, viewport.width, viewport.height};
                writing.reset();

                const auto placement = viewport.explicit_rect ? ImagePlacement::FrameViewport : ImagePlacement::Fill;
                const auto fps = get_target_fps();
                if (target.bound_window != window || target.bound_fps != fps || target.placement != placement) {
                    LayerBindingChanged event{window, LayerId::First, ++binding_revision_,
                                              target.published_image.source(), 0, placement, fps,
                                              std::chrono::milliseconds(20), true};
                    if (PresentationEvents::instance().submit(std::move(event))) {
                        target.bound_window = window;
                        target.bound_fps = fps;
                        target.placement = placement;
                    }
                }
                window_lock.unlock();
                if (profile_frame) {
                    const auto end = profile_now();
                    // Wall times at existing boundaries only: do not add GPU waits
                    // or decompose the renderer's fixed-cost algorithms.
                    CFW_LOG_INFO("VisionFrameProfile frame={} camera={} extent={}x{} prepare_ms={} render_ms={} bookkeeping_ms={} reuse_wait_ms={} display_sync_ms={} target_ms={} publish_ms={} total_ms={}",
                        frame_index, cam_handle, w, h,
                        profile_ms(profile_start, render_start), profile_ms(render_start, render_end),
                        profile_ms(render_end, reuse_start), profile_ms(reuse_start, reuse_end),
                        profile_ms(target_end, display_end), profile_ms(reuse_end, target_end),
                        profile_ms(display_end, end), profile_ms(profile_start, end));
                }
            } catch (const std::exception& error) {
                CFW_LOG_ERROR("OpticsSystem: Vision camera {} failed: {}",
                              cam_handle, error.what());
                fail_pending_screenshots(cam_handle);
            }
        };

    auto render_vision_camera = [&](VisionPipelineRuntime& runtime, const RenderView& view,
                                     std::unordered_set<std::uintptr_t>& active_contexts,
                                     const VisionPipelineKey& key,
                                     const std::string* previous_settings = nullptr) -> std::optional<std::string> {
        const bool profile_frame = env_flag_enabled("CORONA_VISION_FRAME_PROFILE");
        const auto start = profile_frame ? std::chrono::steady_clock::now()
                                         : std::chrono::steady_clock::time_point{};
        auto acquired = start;
        VisionCameraFeedback feedback;
        std::optional<std::string> fallback_settings;
        {
            auto locked = lock_render_view(view);
            if (profile_frame) acquired = std::chrono::steady_clock::now();
            if (!locked || locked->camera.vision_render_mode != view.vision_mode ||
                camera_uses_vision_media(locked->camera) != runtime.participating_media) return std::nullopt;
            if (previous_settings && (!locked->camera.window || has_pending_screenshot(view.camera_handle) ||
                locked->camera.vision_restir_settings != *previous_settings)) return std::nullopt;
            if (key.participating_media &&
                (locked->scene->authored_media != key.authored_media ||
                 locked->scene->authored_media_revision != key.authored_media_revision)) return std::nullopt;
            render_locked_vision_camera(runtime, view, *locked, active_contexts, feedback,
                                        previous_settings != nullptr, fallback_settings);
        }
        const auto feedback_start = profile_frame ? std::chrono::steady_clock::now() : start;
        publish_vision_camera_feedback(view.camera_handle, feedback);
        if (profile_frame) {
            CFW_LOG_INFO("VisionAccessProfile frame={} camera={} lock_ms={} feedback_ms={} total_ms={}",
                frame_index, view.camera_handle,
                std::chrono::duration<double, std::milli>(acquired - start).count(),
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - feedback_start).count(),
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
            const auto memory = ocarina::MemoryStats::instance().device_memory();
            CFW_LOG_INFO("VisionMemoryProfile frame={} camera={} device_local_heap_bytes={} "
                         "vma_block_bytes={} vma_allocation_bytes={} vma_unused_bytes={} "
                         "vma_blocks={} vma_allocations={} driver_usage_bytes={} driver_budget_bytes={}",
                         frame_index, view.camera_handle, memory.heapBytes,
                         memory.blockBytes, memory.allocationBytes, memory.unusedBytes(),
                         memory.blockCount, memory.allocationCount,
                         memory.driver ? std::to_string(memory.driver->usageBytes) : "n/a",
                         memory.driver ? std::to_string(memory.driver->budgetBytes) : "n/a");
        }
        return fallback_settings;
    };

    const auto mode_selection = select_vision_render_mode(views);
    if (mode_selection.has_visible_camera) {
        if (mode_selection.conflict &&
            mode_selection.conflict_signature != last_vision_mode_conflict_signature_) {
            last_vision_mode_conflict_signature_ = mode_selection.conflict_signature;
            CFW_LOG_WARNING(
                "OpticsSystem: multiple visible engine-built Vision cameras request different "
                "render modes ({}); camera {} selects the primary runtime '{}'",
                mode_selection.conflict_summary,
                mode_selection.selected_camera,
                std::string(Vision::vision_render_mode_name(mode_selection.mode)));
        } else if (!mode_selection.conflict) {
            last_vision_mode_conflict_signature_ = 0;
        }
        apply_vision_render_mode(mode_selection.mode);
    }

    auto& surface_runtime = active_vision_runtime();

    if (mode_selection.has_visible_camera) {
        sync_vision_dynamic_scene(surface_runtime);
    }

    std::unordered_map<VisionPipelineRuntime*, std::unordered_set<std::uintptr_t>> active_contexts;
    active_contexts.try_emplace(&surface_runtime);
    for (const auto& view : views) {
        auto* runtime = &surface_runtime;
        VisionPipelineKey key{view.vision_mode, view.participating_media};
        if (view.participating_media) {
            auto* scene = Corona::find_scene(view.scene_handle);
            if (!scene || !scene->enabled) continue;
            key.authored_media = scene->authored_media;
            key.authored_media_revision = scene->authored_media_revision;
        }
        // ReSTIR capability checks must run on the requested integrator, even
        // when another camera selected the primary runtime for this frame.
        const bool different_integrator = (view.vision_mode == CameraVisionRenderMode::ReSTIR) !=
                                          (surface_runtime.mode == CameraVisionRenderMode::ReSTIR);
        if (view.participating_media || different_integrator) {
            runtime = &get_or_create_runtime(key);
            if (!runtime->pipeline && !initialize_engine_built_vision_runtime(*runtime, key)) {
                fail_pending_screenshots(view.camera_handle);
                continue;
            }
            if (!active_contexts.contains(runtime)) sync_vision_dynamic_scene(*runtime);
        }
        runtime->last_used_frame = frame_index;
        if (const auto previous_settings = render_vision_camera(*runtime, view, active_contexts[runtime], key)) {
            const auto pt_key = make_vision_pipeline_key(CameraVisionRenderMode::PathTracing);
            auto& pt = get_or_create_runtime(pt_key);
            if (!pt.pipeline && !initialize_engine_built_vision_runtime(pt, pt_key)) continue;
            auto [contexts, first_use] = active_contexts.try_emplace(&pt);
            if (first_use) sync_vision_dynamic_scene(pt);
            pt.last_used_frame = frame_index;
            render_vision_camera(pt, view, contexts->second, pt_key, &*previous_settings);
        }
    }

    // Invalidate histories when their runtime falls idle after a camera mode
    // switch or viewport fallback. Its compiled contexts and bridges are reusable.
    for (const auto& [key, runtime] : vision_runtimes_) {
        if (!key.participating_media && runtime->last_used_frame + 1 == frame_index)
            active_contexts.try_emplace(runtime.get());
    }
    for (auto& [runtime, contexts] : active_contexts) cleanup_runtime_contexts(*runtime, contexts);
    // Old media revisions and disabled views must release their histories.
    for (auto it = vision_runtimes_.begin(); it != vision_runtimes_.end();) {
        if (it->first.participating_media && !active_contexts.contains(it->second.get())) {
            it->second->commit_and_clear_contexts();
            it = vision_runtimes_.erase(it);
        } else {
            ++it;
        }
    }
    if (surface_runtime.pipeline) surface_runtime.pipeline->activate_global_context();
    evict_idle_vision_runtimes(frame_index);
}


bool OpticsSystem::initialize_engine_built_vision_runtime(VisionPipelineRuntime& runtime,
                                                         const VisionPipelineKey& key) {
    auto previous_pipeline = vision::Global::instance().pipeline_shared();
    try {
        const auto& scene_resource = runtime.scene_resource;
        auto pipeline = create_vision_pipeline(key.mode, scene_resource, key.participating_media);
        if (!pipeline) {
            CFW_LOG_ERROR("OpticsSystem: failed to recreate engine-built Vision pipeline");
            if (previous_pipeline) previous_pipeline->activate_global_context();
            return false;
        }
        bind_pipeline_scene_gpu_resource(*pipeline, *scene_resource, key.mode);
        auto& scene = pipeline->scene();
        if (key.participating_media) {
            Vision::configure_vision_media(scene, key.authored_media.get(), true);
        }
        const auto build_signature = compute_vision_scene_signature();
        auto build_result = Vision::build_vision_geometry(scene, key.authored_media.get());
        if (std::getenv("CORONA_DISPLAY_FIRST_FRAME")) {
            CFW_LOG_INFO("Vision initial geometry counts candidates={} instances={} missing={} invalid={} complete={}",
                         build_result.candidate_count, build_result.instance_count, build_result.skipped_no_data,
                         build_result.invalid_data, build_result.complete());
        }
        auto standard_materials = Vision::prepare_standard_materials(scene);
        sync_logical_instances_from_pipeline_scene(*scene_resource, scene);

        const auto env = engine_vision_environment();
        Vision::setup_vision_lights(*pipeline, env);
        pipeline->prepare();
        // Camera GPU buffers exist only after prepare().
        if (const auto camera = active_scene_camera_values()) {
            Vision::sync_vision_camera(*pipeline, *camera);
        }

        runtime.reset_pipeline(std::move(pipeline), key.mode);
        runtime.standard_materials = std::move(standard_materials);
        runtime.bind_dynamic_geometry(build_result);
        runtime.pipeline->activate_global_context();
        const auto current_signature = compute_vision_scene_signature();
        runtime.engine_geometry_available = build_result.complete();
        runtime.waiting_for_initial_imports = build_result.skipped_no_data > 0 && !build_result.invalid_data;
        runtime.engine_geometry_ready = build_result.complete() && current_signature == build_signature;
        runtime.engine_lighting = Vision::make_vision_lighting_state(env);
        runtime.applied_signature = build_result.complete() ? build_signature : 0;
        runtime.pending_signature = current_signature;
        runtime.rebuild_retries = 0;
        return true;
    } catch (const std::exception& e) {
        if (previous_pipeline) previous_pipeline->activate_global_context();
        CFW_LOG_ERROR("OpticsSystem: initializing engine-built Vision scene failed: {}", e.what());
        return false;
    }
}

bool OpticsSystem::load_engine_built_vision_scene(CameraVisionRenderMode requested_mode) {
    const auto key = make_vision_pipeline_key(requested_mode);
    auto& runtime = get_or_create_runtime(key);
    if (!initialize_engine_built_vision_runtime(runtime, key)) return false;
    activate_single_vision_runtime_key(key);
    runtime.pipeline->activate_global_context();
    current_vision_render_mode_ = requested_mode;
    if (requested_mode == CameraVisionRenderMode::SSAT) {
        CFW_LOG_WARNING(
            "OpticsSystem: engine-built Vision scene can only toggle denoise in "
            "Phase 2; requested mode '{}' does not change framebuffer or denoiser type",
            std::string(Vision::vision_render_mode_name(requested_mode)));
    }
    CFW_LOG_INFO("OpticsSystem: restored engine-built Vision scene");
    log_vision_pipeline_diagnostics(*runtime.pipeline, "engine-built mode switch");
    return true;
}

void OpticsSystem::apply_vision_render_mode(CameraVisionRenderMode mode) {
    auto& runtime = active_vision_runtime();
    auto& pipeline = runtime.pipeline;
    if (!pipeline) {
        return;
    }

    auto rekey_active_runtime = [&]() {
        const auto key = make_vision_pipeline_key(runtime.mode);
        if (active_vision_runtime_key_ && *active_vision_runtime_key_ == key) {
            return;
        }
        if (!active_vision_runtime_key_) {
            active_vision_runtime_key_ = key;
            (void)get_or_create_runtime(key);
            CFW_LOG_INFO("OpticsSystem: active Vision runtime key ({})",
                         describe_vision_pipeline_key(key));
            return;
        }
        auto node = vision_runtimes_.extract(*active_vision_runtime_key_);
        if (!node.empty()) {
            node.key() = key;
            vision_runtimes_.insert(std::move(node));
        } else {
            (void)get_or_create_runtime(key);
        }
        active_vision_runtime_key_ = key;
        CFW_LOG_INFO("OpticsSystem: active Vision runtime key ({})",
                     describe_vision_pipeline_key(key));
    };

    if (mode == current_vision_render_mode_) {
        return;
    }

    {
        // A different integrator needs a new renderer descriptor as well as new
        // base/view contexts. Rekeying the old runtime only changes its label.
        if ((mode == CameraVisionRenderMode::ReSTIR) !=
            (current_vision_render_mode_ == CameraVisionRenderMode::ReSTIR)) {
            (void)load_engine_built_vision_scene(mode);
            return;
        }
        const bool was_denoise_enabled =
            Vision::vision_render_mode_uses_denoise(current_vision_render_mode_);
        const bool denoise_enabled = Vision::vision_render_mode_uses_denoise(mode);
        runtime.commit_and_clear_contexts();
        pipeline->set_output_denoise(denoise_enabled);
        if (denoise_enabled && !was_denoise_enabled) {
            prepare_enabled_denoiser_for_runtime_switch(*pipeline);
        }
        if (mode != CameraVisionRenderMode::SSAT) {
            const bool accumulate = mode == CameraVisionRenderMode::ProgressivePathTracing;
            pipeline->frame_buffer()->set_enable_accumulation(accumulate);
            pipeline->frame_buffer()->auto_manage_accumulation_buffer(accumulate);
        }
        pipeline->invalidate();
        runtime.mode = mode;
        current_vision_render_mode_ = mode;
        rekey_active_runtime();
        if (mode == CameraVisionRenderMode::SSAT) {
            CFW_LOG_WARNING(
                "OpticsSystem: requested Vision mode '{}' on engine-built scene; "
                "Phase 2 only toggles denoise without changing framebuffer or denoiser type",
                std::string(Vision::vision_render_mode_name(mode)));
        }
        log_vision_pipeline_diagnostics(
            *pipeline,
            std::string("mode switch ") + std::string(Vision::vision_render_mode_name(mode)));
        return;
    }


}



}  // namespace Corona::Systems
