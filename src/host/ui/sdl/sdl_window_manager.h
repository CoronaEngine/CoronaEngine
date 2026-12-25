#pragma once

// Owns native windows and coordinates their lifetimes on the SDL thread.

#include "sdl_window_geometry.h"
#include <systems/common/window/window_events.h>
#include <optional>

#include <chrono>
#include <cstdint>
#include <functional>
#include <unordered_map>

namespace Corona::Systems::UI {

struct ManagedWindow {
    SDL_Window* window = nullptr;
    SDL_WindowID window_id = 0;
    void* surface = nullptr;  // Native handle, never used as a persistent identity.
    std::uint64_t generation = 0;
    [[nodiscard]] WindowKey key() const noexcept { return {window_id, generation}; }
    bool is_main = false;
    bool removal_acknowledged = false;
    std::optional<WindowClose> removal;
    WindowGeometry geometry{};
    WindowInput::Rect caret{};
    WindowInput::Cursor cursor{WindowInput::Cursor::Default};
    SDL_Keymod modifiers{};
    Uint64 adopted_ns{};
    [[nodiscard]] WindowInfo info() const { return {key(), surface, is_main, geometry}; }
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
    [[nodiscard]] WindowKey create_secondary_window(const char* title, int width, int height);
    [[nodiscard]] ManagedWindow* find(SDL_WindowID id);
    [[nodiscard]] ManagedWindow* find(WindowKey key);
    void refresh_geometry(ManagedWindow& window);
    void refresh_windows();
    void collect_closed();
    bool close_all(std::chrono::milliseconds timeout);

    // Notify observers exactly once. Native calls stay on the owner thread.
    bool adopt_main_window(SDL_Window* window);
    bool adopt_platform_window(SDL_Window* window);
    void forget_platform_window(SDL_WindowID id);
    bool forget_main_window();

    // Lookups.
    [[nodiscard]] SDL_Window* main_window() const { return main_window_; }
    [[nodiscard]] void* main_surface() const;
    [[nodiscard]] const ManagedWindow* find_by_surface(void* surface) const;

    // Iterate all tracked windows (main + secondaries).
    void for_each_window(const std::function<void(const ManagedWindow&)>& fn) const;

    // --- Retirement of an adopted window. ---
    // A timeout keeps the original close request and native window alive.
    bool request_remove_secondary_window(void* surface, std::chrono::milliseconds timeout = std::chrono::seconds(5));
    bool request_remove_surface(void* surface, std::chrono::milliseconds timeout = std::chrono::seconds(5));
    bool destroy_secondary_window(void* surface);


   private:
    bool adopt_window(SDL_Window* window, bool main);
    SDL_Window* main_window_ = nullptr;
    SDL_WindowID main_window_id_ = 0;
    std::unordered_map<SDL_WindowID, ManagedWindow> windows_;
};

}  // namespace Corona::Systems::UI
