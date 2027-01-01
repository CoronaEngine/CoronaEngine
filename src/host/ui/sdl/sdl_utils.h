#pragma once

#include <shared/presentation/window_input.h>

#include <SDL3/SDL.h>

#include <optional>

namespace Corona::Systems::UI {

// Copy text before the next SDL_PollEvent invalidates its payload.
[[nodiscard]] std::optional<WindowInput::Input> translate_sdl_input(const SDL_Event& event, SDL_WindowID window);

[[nodiscard]] WindowInput::Modifiers translate_modifiers(SDL_Keymod keys, SDL_MouseButtonFlags buttons = 0);

}  // namespace Corona::Systems::UI
