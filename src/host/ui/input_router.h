#pragma once

#include <host/panels/panel_input.h>
#include <SDL3/SDL.h>

#include <optional>
#include <unordered_map>
#include <vector>

namespace Corona::Systems::UI {

// Front to back. An empty view blocks input to content behind native controls.
// SDL uses logical client coordinates. Only cross-window drags need the origin.
struct InputRegion {
    Panels::ViewId view;
    SDL_WindowID window;
    SDL_FRect content;
    SDL_FPoint window_origin{};
    SDL_FRect passthrough{};  // Optional hole in a native overlay, also window-local.
};

// Host-thread state only. The input sink outlives the router and may be null in
// native-only builds. No SDL event or borrowed text escapes route().
class InputRouter {
   public:
    explicit InputRouter(Panels::InputSink* sink) : sink_(sink) {}

    // The full SDL client receives input below optional native overlays.
    // Replacing overlays never changes the lifetime of the SDL workspace.
    void set_workspace(std::optional<InputRegion> region);
    void set_layout(std::vector<InputRegion> regions);
    void set_enabled(bool enabled);
    void route(const SDL_Event& event);
    void focus(Panels::ViewId view);
    void reset();

    [[nodiscard]] Panels::ViewId hit_test(SDL_WindowID window, SDL_FPoint position) const;
    [[nodiscard]] Panels::ViewId focused() const { return focused_; }
    [[nodiscard]] bool has_capture() const { return static_cast<bool>(captured_); }
    [[nodiscard]] const InputRegion* focused_region() const;

   private:
    const InputRegion* region(Panels::ViewId view) const;
    const InputRegion* hit(SDL_WindowID window, SDL_FPoint position) const;
    bool send(Panels::ViewId view, Panels::Input input);
    void leave();
    void cancel_capture();
    void pointer(const SDL_Event& event, SDL_WindowID window, SDL_FPoint position);

    Panels::InputSink* sink_;
    std::optional<InputRegion> workspace_;
    std::vector<InputRegion> regions_;
    Panels::ViewId focused_{}, captured_{}, hovered_{};
    Panels::Mouse last_mouse_{};
    SDL_MouseButtonFlags buttons_ = 0;
    std::unordered_map<SDL_WindowID, SDL_Keymod> modifiers_;
    bool enabled_ = true;
};

}  // namespace Corona::Systems::UI
