#pragma once

/**
 * @file display_config.h
 * @brief One source of truth for the window/UI resolution.
 *
 * Precedence:
 *   1. environment ``CORONA_DISPLAY_WIDTH`` / ``CORONA_DISPLAY_HEIGHT``
 *   2. ``CoronaEngine.json`` -> ``display.width`` / ``display.height``
 *   3. 80% of the usable desktop (centered by the window code)
 *   4. 1920x1080 fallback when SDL reports no desktop mode
 *
 * The CEF tab is created from the live SDL window size, so every consumer
 * (window, tab, upload texture, UI render target) starts at the same size.
 */
#include <string>

namespace Corona::Systems::UI {

inline constexpr int kDisplayFallbackWidth = 1920;
inline constexpr int kDisplayFallbackHeight = 1080;
inline constexpr int kDisplayMinSide = 320;
inline constexpr int kDisplayMaxSide = 16384;

struct DisplaySize {
    int width{0};
    int height{0};
    std::string source{"fallback"};
};

/// Resolve the window size from environment, config or the desktop size.
/// ``desktop_width``/``desktop_height`` may be 0 when SDL has no usable bounds.
[[nodiscard]] DisplaySize read_display_settings(int desktop_width, int desktop_height);

}  // namespace Corona::Systems::UI
