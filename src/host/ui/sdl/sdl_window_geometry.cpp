#include "sdl_window_geometry.h"

#include <algorithm>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace Corona::Systems::UI {

bool SdlWindowGeometry::drawable() const {
    return id && visible && logical.x > 0 && logical.y > 0 && pixels.x > 0 && pixels.y > 0;
}

Panels::Geometry SdlWindowGeometry::content_geometry(SDL_FRect bounds) const {
    if (!drawable() || bounds.w <= 0 || bounds.h <= 0) return {};
    const float sx = static_cast<float>(pixels.x) / logical.x;
    const float sy = static_cast<float>(pixels.y) / logical.y;
    return {std::max(1, static_cast<int>(bounds.w)), std::max(1, static_cast<int>(bounds.h)),
            screen_origin.x + static_cast<int>(bounds.x * sx),
            screen_origin.y + static_cast<int>(bounds.y * sy), sx, sy};
}

Panels::Geometry SdlWindowGeometry::workspace_geometry() const {
    return content_geometry({0, 0, static_cast<float>(logical.x), static_cast<float>(logical.y)});
}

std::optional<InputRegion> SdlWindowGeometry::workspace_region(Panels::ViewId view) const {
    if (!drawable() || !view) return std::nullopt;
    return InputRegion{view, id, {0, 0, static_cast<float>(logical.x), static_cast<float>(logical.y)},
                       {static_cast<float>(origin.x), static_cast<float>(origin.y)}};
}

SdlWindowGeometry read_window_geometry(SDL_Window* window) {
    SdlWindowGeometry result;
    if (!window) return result;
    result.id = SDL_GetWindowID(window);
    if (!SDL_GetWindowSize(window, &result.logical.x, &result.logical.y) ||
        !SDL_GetWindowSizeInPixels(window, &result.pixels.x, &result.pixels.y)) return result;
    SDL_GetWindowPosition(window, &result.origin.x, &result.origin.y);
    result.screen_origin = result.origin;
#if defined(_WIN32)
    auto hwnd = static_cast<HWND>(SDL_GetPointerProperty(
        SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    POINT point{};
    if (hwnd && ClientToScreen(hwnd, &point)) {
        result.screen_origin = {static_cast<int>(point.x), static_cast<int>(point.y)};
    }
#endif
    result.visible = !(SDL_GetWindowFlags(window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN));
    return result;
}

}  // namespace Corona::Systems::UI
