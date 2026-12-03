#include <corona/systems/optics/vision_settings.h>

#include <corona/systems/optics/optics_commands.h>
#include <corona/shared_data_hub.h>
#include <horizon/core/logging.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <string>

namespace {
EntityId resolve_camera_handle(EntityId camera_handle) {
    if (camera_handle != 0) {
        return camera_handle;
    }

    std::uintptr_t fallback = 0;
    for (const auto& scene : Corona::all_scenes()) {
        if (scene.active_camera_handle != 0) {
            if (scene.enabled) {
                return scene.active_camera_handle;
            }
            if (fallback == 0) {
                fallback = scene.active_camera_handle;
            }
        } else if (!scene.camera_handles.empty() && fallback == 0) {
            fallback = scene.camera_handles.front();
        }
    }
    return fallback;
}

Corona::CameraVisionRenderMode parse_vision_render_mode(const std::string& mode) {
    std::string value = mode;
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    std::replace(value.begin(), value.end(), '-', '_');
    if (value == "restir" || value == "vision_restir") {
        return Corona::CameraVisionRenderMode::ReSTIR;
    }
    if (value == "progressive_path_tracing") {
        return Corona::CameraVisionRenderMode::ProgressivePathTracing;
    }
    if (value == "svgf" || value == "vision_svgf") {
        return Corona::CameraVisionRenderMode::SVGF;
    }
    if (value == "ssat" || value == "vision_ssat") {
        return Corona::CameraVisionRenderMode::SSAT;
    }
    return Corona::CameraVisionRenderMode::PathTracing;
}

std::string vision_render_mode_to_string(Corona::CameraVisionRenderMode mode) {
    switch (mode) {
        case Corona::CameraVisionRenderMode::ReSTIR:
            return "restir";
        case Corona::CameraVisionRenderMode::ProgressivePathTracing:
            return "path_tracing";
        case Corona::CameraVisionRenderMode::SVGF:
            return "path_tracing";
        case Corona::CameraVisionRenderMode::SSAT:
            return "ssat";
        case Corona::CameraVisionRenderMode::PathTracing:
        default:
            return "path_tracing";
    }
}
}  // namespace

namespace Corona::API {
void set_vision_render_mode(const std::string& mode, EntityId camera_handle) {
    const auto resolved_handle = resolve_camera_handle(camera_handle);
    if (resolved_handle == 0) {
        CFW_LOG_WARNING("[set_vision_render_mode] No camera is available");
        return;
    }

    CameraStateUpdateCommand command{};
    command.camera_handle = resolved_handle;
    command.fields = CameraStateUpdateField::VisionRenderMode;
    command.vision_render_mode = parse_vision_render_mode(mode);
    if (command.vision_render_mode == CameraVisionRenderMode::SVGF) {
        command.vision_render_mode = CameraVisionRenderMode::PathTracing;
        command.fields = command.fields | CameraStateUpdateField::VisionDenoise;
        command.vision_denoise = true;
    }
    if (command.vision_render_mode == CameraVisionRenderMode::ProgressivePathTracing) {
        command.vision_render_mode = CameraVisionRenderMode::PathTracing;
        command.fields = command.fields | CameraStateUpdateField::VisionAccumulation;
        command.vision_accumulation = true;
    }
    SharedDataHub::instance().enqueue_camera_state_update(command);
}

std::string get_vision_render_mode(EntityId camera_handle) {
    const auto resolved_handle = resolve_camera_handle(camera_handle);
    if (resolved_handle != 0) {
        // 读快照 + 待处理命令（快照 ⊕ pending）：外部线程不再拿相机槽锁。
        const auto camera_view = SharedDataHub::instance().camera_view(resolved_handle);
        return vision_render_mode_to_string(camera_view.vision_render_mode);
    }
    return "path_tracing";
}

void set_vision_denoise(bool enabled, EntityId camera_handle) {
    const auto resolved_handle = resolve_camera_handle(camera_handle);
    if (resolved_handle == 0) {
        CFW_LOG_WARNING("[set_vision_denoise] No camera is available");
        return;
    }

    CameraStateUpdateCommand command{};
    command.camera_handle = resolved_handle;
    command.fields = CameraStateUpdateField::VisionDenoise;
    command.vision_denoise = enabled;
    SharedDataHub::instance().enqueue_camera_state_update(command);
}

static std::string vision_denoiser_name(CameraVisionDenoiser type) {
    switch (type) {
        case CameraVisionDenoiser::SVGF: return "svgf";
        case CameraVisionDenoiser::ReBLUR: return "reblur";
        case CameraVisionDenoiser::ReLAX: return "relax";
        default: return "scene";
    }
}

void set_vision_denoiser(const std::string& type, EntityId camera_handle) {
    const auto resolved_handle = resolve_camera_handle(camera_handle);
    if (resolved_handle == 0) return;
    CameraStateUpdateCommand command{};
    command.camera_handle = resolved_handle;
    command.fields = CameraStateUpdateField::VisionDenoiser;
    if (type == "svgf" || type == "SVGF") command.vision_denoiser = CameraVisionDenoiser::SVGF;
    else if (type == "reblur" || type == "ReBLUR" || type == "REBLUR") command.vision_denoiser = CameraVisionDenoiser::ReBLUR;
    else if (type == "relax" || type == "ReLAX" || type == "RELAX") command.vision_denoiser = CameraVisionDenoiser::ReLAX;
    else if (type != "scene") return;
    SharedDataHub::instance().enqueue_camera_state_update(command);
}

std::string get_vision_denoiser(EntityId camera_handle) {
    const auto resolved_handle = resolve_camera_handle(camera_handle);
    if (resolved_handle != 0) {
        // 读快照 + 待处理命令（快照 ⊕ pending）：外部线程不再拿相机槽锁。
        const auto camera_view = SharedDataHub::instance().camera_view(resolved_handle);
        return vision_denoiser_name(camera_view.vision_denoiser);
    }
    return "scene";
}

std::string get_requested_vision_denoiser(EntityId camera_handle) {
    const auto resolved_handle = resolve_camera_handle(camera_handle);
    if (const auto requested = SharedDataHub::instance().requested_camera_vision(
            resolved_handle, Corona::CameraVisionSetting::Denoiser)) {
        return vision_denoiser_name(requested->denoiser);
    }
    return get_vision_denoiser(resolved_handle);
}

bool get_vision_denoise(EntityId camera_handle) {
    const auto resolved_handle = resolve_camera_handle(camera_handle);
    if (resolved_handle != 0) {
        // 读快照 + 待处理命令（快照 ⊕ pending）：外部线程不再拿相机槽锁。
        const auto camera_view = SharedDataHub::instance().camera_view(resolved_handle);
        return camera_view.vision_denoise;
    }
    return false;
}

void set_vision_settings(VisionSettingsFamily family, const nlohmann::json& settings, EntityId camera_handle) {
    const auto handle = resolve_camera_handle(camera_handle);
    if (!handle || !settings.is_object()) return;
    CameraStateUpdateCommand command{};
    command.camera_handle = handle;
    switch (family) {
    case VisionSettingsFamily::Pt: command.fields = CameraStateUpdateField::VisionPtSettings; command.vision_pt_settings = settings; break;
    case VisionSettingsFamily::Restir: command.fields = CameraStateUpdateField::VisionRestirSettings; command.vision_restir_settings = settings; break;
    case VisionSettingsFamily::Reblur: command.fields = CameraStateUpdateField::VisionReblurSettings; command.vision_reblur_settings = settings; break;
    case VisionSettingsFamily::Relax: command.fields = CameraStateUpdateField::VisionRelaxSettings; command.vision_relax_settings = settings; break;
    }
    SharedDataHub::instance().enqueue_camera_state_update(std::move(command));
}

nlohmann::json get_requested_vision_settings(VisionSettingsFamily family, EntityId camera_handle) {
    const auto handle = resolve_camera_handle(camera_handle);
    auto& hub = SharedDataHub::instance();
    switch (family) {
    case VisionSettingsFamily::Pt:
        if (const auto pending = hub.requested_camera_vision(handle, Corona::CameraVisionSetting::PtSettings)) return pending->json;
        if (auto camera = Corona::find_camera(handle)) return camera->vision_pt_settings;
        break;
    case VisionSettingsFamily::Restir:
        if (const auto pending = hub.requested_camera_vision(handle, Corona::CameraVisionSetting::RestirSettings)) return pending->json;
        if (auto camera = Corona::find_camera(handle)) return camera->vision_restir_settings;
        break;
    case VisionSettingsFamily::Reblur:
        if (const auto pending = hub.requested_camera_vision(handle, Corona::CameraVisionSetting::ReblurSettings)) return pending->json;
        if (auto camera = Corona::find_camera(handle)) return camera->vision_reblur_settings;
        break;
    case VisionSettingsFamily::Relax:
        if (const auto pending = hub.requested_camera_vision(handle, Corona::CameraVisionSetting::RelaxSettings)) return pending->json;
        if (auto camera = Corona::find_camera(handle)) return camera->vision_relax_settings;
        break;
    }
    return nlohmann::json::object();
}

nlohmann::json get_effective_vision_settings(VisionSettingsFamily family, EntityId camera_handle) {
    if (auto camera = Corona::find_camera(resolve_camera_handle(camera_handle))) {
        switch (family) {
        case VisionSettingsFamily::Pt: return camera->vision_pt_effective_settings;
        case VisionSettingsFamily::Restir: return camera->vision_restir_effective_settings;
        case VisionSettingsFamily::Reblur: return camera->vision_reblur_effective_settings;
        case VisionSettingsFamily::Relax: return camera->vision_relax_effective_settings;
        }
    }
    return nlohmann::json::object();
}

nlohmann::json get_vision_reblur_contexts(EntityId camera_handle) {
    if (auto camera = Corona::find_camera(resolve_camera_handle(camera_handle)))
        return camera->vision_reblur_context_settings;
    return nlohmann::json::object();
}

void set_vision_pt_settings(const std::string& json, EntityId camera_handle) {
    const auto value = nlohmann::json::parse(json, nullptr, false);
    if (value.is_object()) set_vision_settings(VisionSettingsFamily::Pt, value, camera_handle);
}
std::string get_requested_vision_pt_settings(EntityId camera_handle) {
    return get_requested_vision_settings(VisionSettingsFamily::Pt, camera_handle).dump();
}
std::string get_effective_vision_pt_settings(EntityId camera_handle) {
    return get_effective_vision_settings(VisionSettingsFamily::Pt, camera_handle).dump();
}

void set_vision_restir_settings(const std::string& json, EntityId camera_handle) {
    const auto value = nlohmann::json::parse(json, nullptr, false);
    if (value.is_object()) set_vision_settings(VisionSettingsFamily::Restir, value, camera_handle);
}
std::string get_requested_vision_restir_settings(EntityId camera_handle) {
    return get_requested_vision_settings(VisionSettingsFamily::Restir, camera_handle).dump();
}
std::string get_effective_vision_restir_settings(EntityId camera_handle) {
    return get_effective_vision_settings(VisionSettingsFamily::Restir, camera_handle).dump();
}

void set_vision_reblur_settings(const std::string& json, EntityId camera_handle) {
    const auto value = nlohmann::json::parse(json, nullptr, false);
    if (value.is_object()) set_vision_settings(VisionSettingsFamily::Reblur, value, camera_handle);
}
std::string get_requested_vision_reblur_settings(EntityId camera_handle) {
    return get_requested_vision_settings(VisionSettingsFamily::Reblur, camera_handle).dump();
}
std::string get_effective_vision_reblur_settings(EntityId camera_handle) {
    return get_effective_vision_settings(VisionSettingsFamily::Reblur, camera_handle).dump();
}

void set_vision_relax_settings(const std::string& json, EntityId camera_handle) {
    const auto value = nlohmann::json::parse(json, nullptr, false);
    if (value.is_object()) set_vision_settings(VisionSettingsFamily::Relax, value, camera_handle);
}
std::string get_requested_vision_relax_settings(EntityId camera_handle) {
    return get_requested_vision_settings(VisionSettingsFamily::Relax, camera_handle).dump();
}
std::string get_effective_vision_relax_settings(EntityId camera_handle) {
    return get_effective_vision_settings(VisionSettingsFamily::Relax, camera_handle).dump();
}

bool get_requested_vision_denoise(EntityId camera_handle) {
    const auto resolved_handle = resolve_camera_handle(camera_handle);
    if (resolved_handle == 0) {
        return false;
    }
    if (const auto requested = SharedDataHub::instance().requested_camera_vision(
            resolved_handle, Corona::CameraVisionSetting::Denoise)) {
        return requested->enabled;
    }
    return get_vision_denoise(resolved_handle);
}

void set_vision_accumulation(bool enabled, EntityId camera_handle) {
    const auto resolved_handle = resolve_camera_handle(camera_handle);
    if (resolved_handle == 0) {
        CFW_LOG_WARNING("[set_vision_accumulation] No camera is available");
        return;
    }

    CameraStateUpdateCommand command{};
    command.camera_handle = resolved_handle;
    command.fields = CameraStateUpdateField::VisionAccumulation;
    command.vision_accumulation = enabled;
    SharedDataHub::instance().enqueue_camera_state_update(command);
}

bool get_vision_accumulation(EntityId camera_handle) {
    const auto resolved_handle = resolve_camera_handle(camera_handle);
    if (resolved_handle != 0) {
        // 读快照 + 待处理命令（快照 ⊕ pending）：外部线程不再拿相机槽锁。
        const auto camera_view = SharedDataHub::instance().camera_view(resolved_handle);
        return camera_view.vision_accumulation;
    }
    return false;
}

bool get_requested_vision_accumulation(EntityId camera_handle) {
    const auto resolved_handle = resolve_camera_handle(camera_handle);
    if (resolved_handle == 0) {
        return false;
    }
    if (const auto requested = SharedDataHub::instance().requested_camera_vision(
            resolved_handle, Corona::CameraVisionSetting::Accumulation)) {
        return requested->enabled;
    }
    return get_vision_accumulation(resolved_handle);
}

void set_vision_stable_planes(bool enabled, EntityId camera_handle) {
    const auto resolved_handle = resolve_camera_handle(camera_handle);
    if (resolved_handle == 0) {
        CFW_LOG_WARNING("[set_vision_stable_planes] No camera is available");
        return;
    }

    CameraStateUpdateCommand command{};
    command.camera_handle = resolved_handle;
    command.fields = CameraStateUpdateField::VisionStablePlanes;
    command.vision_stable_planes = enabled;
    SharedDataHub::instance().enqueue_camera_state_update(command);
}

bool get_vision_stable_planes(EntityId camera_handle) {
    const auto resolved_handle = resolve_camera_handle(camera_handle);
    if (resolved_handle != 0) {
        // 读快照 + 待处理命令（快照 ⊕ pending）：外部线程不再拿相机槽锁。
        const auto camera_view = SharedDataHub::instance().camera_view(resolved_handle);
        return camera_view.vision_stable_planes;
    }
    return false;
}

bool get_requested_vision_stable_planes(EntityId camera_handle) {
    const auto resolved_handle = resolve_camera_handle(camera_handle);
    if (resolved_handle == 0) {
        return false;
    }
    if (const auto requested = SharedDataHub::instance().requested_camera_vision(
            resolved_handle, Corona::CameraVisionSetting::StablePlanes)) {
        return requested->enabled;
    }
    return get_vision_stable_planes(resolved_handle);
}
}  // namespace Corona::API