#pragma once

#include <core/shared_data_hub.h>

#include "base/import/parameter_set.h"

#include <string_view>

namespace Corona::Systems::Vision {

// The two conventional path tracers differ only in accumulation. SSAT has
// a different framebuffer layout, even though its integrator is also PT.
[[nodiscard]] constexpr bool can_share_vision_pipeline(
    CameraVisionRenderMode a, CameraVisionRenderMode b) noexcept {
    using M = CameraVisionRenderMode;
    const auto conventional = [](M m) {
        return m == M::PathTracing || m == M::ProgressivePathTracing;
    };
    return a == b || (conventional(a) && conventional(b));
}

[[nodiscard]] std::string_view vision_render_mode_name(
    CameraVisionRenderMode mode) noexcept;

[[nodiscard]] bool vision_render_mode_uses_denoise(
    CameraVisionRenderMode mode) noexcept;

void configure_vision_scene_for_mode(::vision::DataWrap& data,
                                     CameraVisionRenderMode mode);

}  // namespace Corona::Systems::Vision
