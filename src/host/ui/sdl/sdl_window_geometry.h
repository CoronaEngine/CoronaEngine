#pragma once

#include <SDL3/SDL.h>
#include <systems/common/window/window_events.h>

namespace Corona::Systems::UI {

// Native client coordinates are logical. Screen origin and drawable extent
// are physical so captured pointers can move across displays of different DPI.
[[nodiscard]] WindowGeometry read_window_geometry(SDL_Window* window);
[[nodiscard]] SDL_FPoint map_pointer(SDL_FPoint point, const WindowGeometry& from, const WindowGeometry& to);

}  // namespace Corona::Systems::UI
