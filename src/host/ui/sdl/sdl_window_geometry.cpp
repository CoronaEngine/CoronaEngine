#include "sdl_window_geometry.h"

#if defined(_WIN32)
#include <windows.h>
#endif

namespace Corona::Systems::UI {

WindowGeometry read_window_geometry(SDL_Window* window) {
    WindowGeometry result{};
    if (!window || !SDL_GetWindowSize(window, &result.width, &result.height) ||
        !SDL_GetWindowSizeInPixels(window, &result.pixel_width, &result.pixel_height)) return {};
    SDL_GetWindowPosition(window, &result.screen_x, &result.screen_y);
#if defined(_WIN32)
    auto hwnd = static_cast<HWND>(SDL_GetPointerProperty(
        SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    POINT point{};
    if (hwnd && ClientToScreen(hwnd, &point)) {
        result.screen_x = point.x;
        result.screen_y = point.y;
    }
#endif
    result.visible = !(SDL_GetWindowFlags(window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN));
    return result;
}

SDL_FPoint map_pointer(SDL_FPoint p, const WindowGeometry& from, const WindowGeometry& to) {
    if (!from.drawable() || !to.drawable()) return {};
    return {((from.screen_x - to.screen_x) + p.x * from.scale_x()) / to.scale_x(),
            ((from.screen_y - to.screen_y) + p.y * from.scale_y()) / to.scale_y()};
}

}  // namespace Corona::Systems::UI
