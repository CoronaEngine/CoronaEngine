#pragma once

// Tracks adopted SDL windows and coordinates Display registration and retirement.

#include "sdl_window_geometry.h"
#include <systems/common/window/window_key.h>
#include <systems/common/display_surface_lifecycle.h>
#include <optional>

#include <chrono>
#include <cstdint>
#include <functional>
#include <unordered_map>

namespace Corona::Systems::UI {

struct ManagedWindow {
    SDL_Window* window = nullptr;
    SDL_WindowID window_id = 0;
    void* surface = nullptr;  // native handle (HWND/NSWindow*); DisplaySystem surface key
    std::uint64_t generation = 0;
    [[nodiscard]] WindowKey key() const noexcept { return {window_id, generation}; }
    bool is_main = false;
    bool removal_acknowledged = false;
    std::optional<Display::SurfaceCompletionTicket> removal;
};

// Returns nullptr on unsupported platforms or failure.
[[nodiscard]] void* native_surface_from_sdl_window(SDL_Window* window);

class SdlWindowManager {
   public:
    // The SDL main thread owns the window set and processes all lifecycle changes.
    static SdlWindowManager& instance();

    SdlWindowManager() = default;

    // Creating the host client and publishing its surface are separate so
    // failed startup can unwind before the Display thread has started.
    [[nodiscard]] SDL_Window* create_main_window();
    void destroy_main_window(SDL_Window*& window);
    void cancel_startup(SDL_Window*& window);

    // Register exactly once per window lifetime. Neither call waits for Display.
    bool adopt_main_window(SDL_Window* window);
    bool adopt_platform_window(SDL_Window* window);
    void forget_platform_window(SDL_WindowID id);
    bool forget_main_window();
    // Publish physical camera dimensions independently of rendering and paint.
    [[nodiscard]] SdlWindowGeometry refresh_main_geometry();

    // Lookups.
    [[nodiscard]] SDL_Window* main_window() const { return main_window_; }
    [[nodiscard]] void* main_surface() const;
    [[nodiscard]] const ManagedWindow* find_by_surface(void* surface) const;

    // Iterate all tracked windows (main + secondaries).
    void for_each_window(const std::function<void(const ManagedWindow&)>& fn) const;

    // --- Retirement of an adopted window. ---
    // Request Display retirement and hide the native window. Returns true only when the
    // Display acknowledgement was received; a timeout leaves the hidden window tracked.
    bool request_remove_secondary_window(void* surface, std::chrono::milliseconds timeout = std::chrono::seconds(5));
    bool request_remove_surface(void* surface, std::chrono::milliseconds timeout = std::chrono::seconds(5));
    // Final destruction after Vulkan image state has been unregistered. Refuses to destroy
    // a window whose Display retirement was not acknowledged.
    bool destroy_secondary_window(void* surface);


   private:
    bool adopt_window(SDL_Window* window, bool main);
    SDL_Window* main_window_ = nullptr;
    SDL_WindowID main_window_id_ = 0;
    SDL_Point main_pixels_{};
    std::unordered_map<SDL_WindowID, ManagedWindow> windows_;
};

}  // namespace Corona::Systems::UI
