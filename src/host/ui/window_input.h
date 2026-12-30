#pragma once

#include <SDL3/SDL.h>
#include <memory>
namespace Corona::Host { struct GameMouse; }
#include <systems/common/window/window_events.h>

namespace Corona::Systems::UI {

struct ManagedWindow;
[[nodiscard]] SDL_WindowID event_window_id(const SDL_Event& event);

class WindowInputRouter {
   public:
    void begin_batch(SDL_Window* primary);
    void route(ManagedWindow& window, const SDL_Event& event);
    void release(WindowKey key);
    void reset();
    void sync_platform();
    [[nodiscard]] WindowKey focused() const { return focused_; }
    [[nodiscard]] WindowKey captured() const { return captured_; }

   private:
    bool send(WindowKey key, const WindowInput::Input& input);
    void focus(WindowKey key);
    void leave();
    void sync_game_mouse(SDL_Window* primary);
    std::shared_ptr<const Host::GameMouse> applied_mouse_;
    SDL_WindowID mouse_window_{};
    bool suspended_{};
    void pointer(const ManagedWindow& window, const SDL_Event& event);
    WindowKey focused_{}, captured_{}, hovered_{}, text_window_{}, game_text_window_{};
    [[nodiscard]] WindowKey text_owner() const { return game_text_window_ ? game_text_window_ : focused_; }
    WindowInput::Mouse last_mouse_{};
    SDL_MouseButtonFlags buttons_{};
    bool capture_applied_{};
    bool gameplay_{}, editor_play_{};
    SDL_Cursor* cursor_{};
    WindowInput::Cursor cursor_kind_{};
};

}  // namespace Corona::Systems::UI
