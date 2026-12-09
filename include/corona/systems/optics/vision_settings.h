#pragma once

// Vision render settings for one camera. These never were scene data: the scene API used to
// declare them because the editor was the only caller. They moved here so the scene API can be
// deleted while the renderer keeps its knobs.

#include <corona/kernel/entity_id.h>

#include <nlohmann/json_fwd.hpp>

#include <string>
#include <vector>

namespace Corona::API {
/// Set the Vision algorithm without changing independent denoise/accumulation preferences.
/// Legacy "svgf" selects "path_tracing" and enables denoise; "ssat" remains supported.
/// Legacy "progressive_path_tracing" selects "path_tracing" and enables accumulation.
void set_vision_render_mode(const std::string& mode, EntityId camera_handle = 0);

/// 获取当前 camera 请求的 Vision 渲染技术。
[[nodiscard]] std::string get_vision_render_mode(EntityId camera_handle = 0);

/// Queue an independent SVGF preference for this camera (disabled by default).
void set_vision_denoise(bool enabled, EntityId camera_handle = 0);

/// Return the camera's committed SVGF preference.
[[nodiscard]] bool get_vision_denoise(EntityId camera_handle = 0);

/// Return the latest uncommitted preference, or committed state when none is pending.
/// Persistence uses this to preserve setter requests even while a render update is in flight.
[[nodiscard]] bool get_requested_vision_denoise(EntityId camera_handle = 0);

/// Select "scene", "svgf", "reblur" or "relax", independently of the enable switch.
void set_vision_denoiser(const std::string& type, EntityId camera_handle = 0);
[[nodiscard]] std::string get_vision_denoiser(EntityId camera_handle = 0);
[[nodiscard]] std::string get_requested_vision_denoiser(EntityId camera_handle = 0);
enum class VisionSettingsFamily { Pt, Restir, Reblur, Relax };
void set_vision_settings(VisionSettingsFamily family, const nlohmann::json& settings, EntityId camera_handle);
[[nodiscard]] nlohmann::json get_requested_vision_settings(VisionSettingsFamily family, EntityId camera_handle);
[[nodiscard]] nlohmann::json get_effective_vision_settings(VisionSettingsFamily family, EntityId camera_handle);
[[nodiscard]] nlohmann::json get_vision_reblur_contexts(EntityId camera_handle);
// String adapters for independent legacy callers. Native communication uses values.
void set_vision_reblur_settings(const std::string& json, EntityId camera_handle = 0);
void set_vision_pt_settings(const std::string& json, EntityId camera_handle = 0);
void set_vision_restir_settings(const std::string& json, EntityId camera_handle = 0);
void set_vision_relax_settings(const std::string& json, EntityId camera_handle = 0);
[[nodiscard]] std::string get_requested_vision_reblur_settings(EntityId camera_handle = 0);
[[nodiscard]] std::string get_requested_vision_pt_settings(EntityId camera_handle = 0);
[[nodiscard]] std::string get_requested_vision_restir_settings(EntityId camera_handle = 0);
[[nodiscard]] std::string get_requested_vision_relax_settings(EntityId camera_handle = 0);
[[nodiscard]] std::string get_effective_vision_reblur_settings(EntityId camera_handle = 0);
[[nodiscard]] std::string get_effective_vision_pt_settings(EntityId camera_handle = 0);
[[nodiscard]] std::string get_effective_vision_restir_settings(EntityId camera_handle = 0);
[[nodiscard]] std::string get_effective_vision_relax_settings(EntityId camera_handle = 0);

/// Queue an independent accumulation preference for this camera (disabled by default).
void set_vision_accumulation(bool enabled, EntityId camera_handle = 0);

/// Return the camera's committed accumulation preference.
[[nodiscard]] bool get_vision_accumulation(EntityId camera_handle = 0);

/// Return the latest uncommitted preference, or committed state when none is pending.
/// Persistence uses this while a render update is in flight.
[[nodiscard]] bool get_requested_vision_accumulation(EntityId camera_handle = 0);

/// Queue an independent stable-plane preference for this camera (enabled by default).
void set_vision_stable_planes(bool enabled, EntityId camera_handle = 0);

/// Return the camera's committed stable-plane preference.
[[nodiscard]] bool get_vision_stable_planes(EntityId camera_handle = 0);

/// Return the latest uncommitted preference, or committed state when none is pending.
/// Persistence uses this while a render update is in flight.
[[nodiscard]] bool get_requested_vision_stable_planes(EntityId camera_handle = 0);


}  // namespace Corona::API
