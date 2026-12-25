#include <host/ui/sdl/sdl_window_manager.h>
#include <host/ui/display_config.h>
#include <host/ui/input_mode.h>
#include <memory/gpu_mem_ledger.h>

#include <horizon/core/logging.h>
#include <algorithm>
#include <chrono>
#include <cstdint>

namespace Corona::Systems::UI {

SdlWindowManager& SdlWindowManager::instance() {
    static SdlWindowManager manager;
    return manager;
}

void* native_surface_from_sdl_window(SDL_Window* window) {
    if (window == nullptr) {
        return nullptr;
    }
    void* native_handle = nullptr;
#if defined(_WIN32)
    native_handle = SDL_GetPointerProperty(
        SDL_GetWindowProperties(window),
        SDL_PROP_WINDOW_WIN32_HWND_POINTER,
        nullptr);
#elif defined(__APPLE__)
    native_handle = SDL_GetPointerProperty(
        SDL_GetWindowProperties(window),
        SDL_PROP_WINDOW_COCOA_WINDOW_POINTER,
        nullptr);
#elif defined(__linux__)
    // X11: the window id is the presentation handle. Horizon creates the Vulkan
    // surface from it with its own display connection. Wayland would need the
    // wl_display/wl_surface pair and is not wired up yet.
    const SDL_WindowID x11_window = static_cast<SDL_WindowID>(SDL_GetNumberProperty(
        SDL_GetWindowProperties(window), SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
    if (x11_window != 0) {
        native_handle = reinterpret_cast<void*>(static_cast<uintptr_t>(x11_window));
    }
#endif
    return native_handle;
}

SDL_Window* SdlWindowManager::create_main_window() {
    if (main_window_) return nullptr;
    // Forward pre-edit text while the OS owns the candidate list.
    SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "composition");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        CFW_LOG_ERROR("Failed to initialize SDL: {}", SDL_GetError());
        return nullptr;
    }

    SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");

    int initial_x = SDL_WINDOWPOS_CENTERED;
    int initial_y = SDL_WINDOWPOS_CENTERED;
    SDL_DisplayID primary_display = SDL_GetPrimaryDisplay();
    const SDL_DisplayMode* desktop_mode = nullptr;
    if (primary_display != 0) {
        desktop_mode = SDL_GetDesktopDisplayMode(primary_display);
    }

    int desktop_width = 0;
    int desktop_height = 0;
    SDL_Rect usable_bounds{};
    if (SDL_GetDisplayUsableBounds(primary_display, &usable_bounds) &&
        usable_bounds.w > 0 && usable_bounds.h > 0) {
        desktop_width = usable_bounds.w;
        desktop_height = usable_bounds.h;
    } else if (desktop_mode != nullptr) {
        desktop_width = desktop_mode->w;
        desktop_height = desktop_mode->h;
    }

    // One source of truth: CoronaEngine.json display / env / 80% of the desktop.
    const auto display = read_display_settings(desktop_width, desktop_height);
    const int initial_width = display.width;
    const int initial_height = display.height;
    if (usable_bounds.w > 0 && usable_bounds.h > 0) {
        initial_x = usable_bounds.x + (usable_bounds.w - initial_width) / 2;
        initial_y = usable_bounds.y + (usable_bounds.h - initial_height) / 2;
    }
    CFW_LOG_NOTICE("[UI] display {}x{} (source={})", initial_width, initial_height, display.source);

    auto* window = SDL_CreateWindow("Corona Engine (Horizon)", initial_width, initial_height,
                                    SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN);
    if (window == nullptr) {
        CFW_LOG_ERROR("Failed to create window: {}", SDL_GetError());
        SDL_Quit();
        return nullptr;
    }

    SDL_SetWindowPosition(window, initial_x, initial_y);
    if (!game_mode_enabled()) {
        SDL_StartTextInput(window);
    }

    // 记录系统物理内存总量（MiB→字节），供 GeometrySystem 作为 RAM 预算分母。
    // 在此处获取：UI 本就链接 SDL，避免让 geometry 依赖 SDL，且保持跨平台。
    Corona::Memory::system_ram_bytes().store(
        static_cast<std::uint64_t>(SDL_GetSystemRAM()) * 1024ull * 1024ull,
        std::memory_order_relaxed);
    return window;
}

void SdlWindowManager::destroy_main_window(SDL_Window*& window) {
    if (!window || (main_window_ && window != main_window_) || !forget_main_window()) return;
    SDL_StopTextInput(window);
    SDL_DestroyWindow(window);
    window = nullptr;
    SDL_Quit();
}

WindowKey SdlWindowManager::create_secondary_window(const char* title, int width, int height) {
    if (!main_window_ || width <= 0 || height <= 0) return {};
    auto* window = SDL_CreateWindow(title, width, height, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN);
    if (!window) return {};
    if (!adopt_platform_window(window)) {
        SDL_DestroyWindow(window);
        return {};
    }
    auto& managed = windows_.at(SDL_GetWindowID(window));
    if (!SDL_ShowWindow(window)) {
        request_remove_surface(managed.surface, std::chrono::milliseconds::zero());
        collect_closed();
        return {};
    }
    refresh_geometry(managed);
    return managed.key();
}

ManagedWindow* SdlWindowManager::find(SDL_WindowID id) {
    const auto it = windows_.find(id);
    return it == windows_.end() ? nullptr : &it->second;
}

ManagedWindow* SdlWindowManager::find(WindowKey key) {
    auto* managed = find(key.id);
    return managed && managed->key() == key ? managed : nullptr;
}

bool SdlWindowManager::adopt_main_window(SDL_Window* window) {
    return adopt_window(window, true);
}

void* SdlWindowManager::main_surface() const {
    const auto it = windows_.find(main_window_id_);
    return it != windows_.end() ? it->second.surface : nullptr;
}

bool SdlWindowManager::adopt_platform_window(SDL_Window* window) {
    return adopt_window(window, false);
}

bool SdlWindowManager::adopt_window(SDL_Window* window, bool main) {
    const auto surface = native_surface_from_sdl_window(window);
    if (!window || !surface) return false;
    const auto id = SDL_GetWindowID(window);
    if (!id || (main && main_window_ && main_window_ != window)) return false;
    if (const auto existing = windows_.find(id); existing != windows_.end()) {
        const auto& item = existing->second;
        return !item.removal && item.window == window && item.surface == surface && item.is_main == main;
    }
    // Process-wide, main thread only. A recycled SDL ID or native handle must
    // never inherit a reader or completion ticket from a previous window.
    static std::uint64_t next_generation = 0;
    auto& managed = windows_.try_emplace(id).first->second;
    managed.window = window;
    managed.window_id = id;
    managed.surface = surface;
    managed.is_main = main;
    managed.generation = ++next_generation;
    managed.adopted_ns = SDL_GetTicksNS();
    if (main) {
        main_window_ = window;
        main_window_id_ = id;
    }
    managed.geometry = read_window_geometry(window);
    WindowEvents::instance().opened(managed.info());
    return true;
}

void SdlWindowManager::refresh_geometry(ManagedWindow& managed) {
    if (managed.removal) return;
    const auto geometry = read_window_geometry(managed.window);
    if (managed.geometry == geometry) return;
    managed.geometry = geometry;
    WindowEvents::instance().changed(managed.info());
}

void SdlWindowManager::refresh_windows() {
    for (auto& [id, managed] : windows_) refresh_geometry(managed);
}

void SdlWindowManager::forget_platform_window(SDL_WindowID id) {
    const auto it = windows_.find(id);
    if (it != windows_.end() && !it->second.is_main && it->second.removal_acknowledged)
        windows_.erase(it);
}

bool SdlWindowManager::forget_main_window() {
    const auto it = windows_.find(main_window_id_);
    if (it == windows_.end()) return true;
    if (!it->second.removal_acknowledged) return false;
    windows_.erase(it);
    main_window_ = nullptr;
    main_window_id_ = 0;
    return true;
}

const ManagedWindow* SdlWindowManager::find_by_surface(void* surface) const {
    if (surface == nullptr) {
        return nullptr;
    }
    for (const auto& [id, managed] : windows_) {
        if (managed.surface == surface) {
            return &managed;
        }
    }
    return nullptr;
}

void SdlWindowManager::for_each_window(const std::function<void(const ManagedWindow&)>& fn) const {
    if (!fn) {
        return;
    }
    for (const auto& [id, managed] : windows_) {
        fn(managed);
    }
}

bool SdlWindowManager::request_remove_surface(void* surface, std::chrono::milliseconds timeout) {
    if (surface == nullptr) {
        return false;
    }

    const auto* entry = find_by_surface(surface);
    if (!entry) return false;
    auto& managed = windows_.at(entry->window_id);
    if (managed.removal_acknowledged) return true;
    if (!managed.removal) {
        managed.removal.emplace();
        SDL_StopTextInput(managed.window);
        SDL_HideWindow(managed.window);
        WindowEvents::instance().closing(managed.key(), *managed.removal);
    }
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + timeout;
    while (!managed.removal->complete()) {
        if (Clock::now() >= deadline) return false;
        // Both surface release and asynchronous client shutdown may require
        // the owner to service messages while the DAG remains alive.
        SDL_PumpEvents();
        WindowEvents::instance().progress();
        for (const auto& ticket : managed.removal->pending) {
            if (const auto result = ticket.result()) {
                if (result->status != WindowResult::Status::Succeeded) return false;
                continue;
            }
            (void)ticket.wait_until(std::min(deadline, Clock::now() + std::chrono::milliseconds(3)));
            break;
        }
    }
    managed.removal_acknowledged = true;
    return true;
}

void SdlWindowManager::collect_closed() {
    for (auto it = windows_.begin(); it != windows_.end();) {
        auto& managed = (it++)->second;
        if (managed.is_main || !managed.removal || !managed.removal->complete()) continue;
        managed.removal_acknowledged = true;
        destroy_secondary_window(managed.surface);
    }
}

bool SdlWindowManager::close_all(std::chrono::milliseconds timeout) {
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + timeout;
    // Start all participants before waiting on a common deadline.
    for (const auto& [id, managed] : windows_)
        request_remove_surface(managed.surface, std::chrono::milliseconds::zero());
    bool done = true;
    for (const auto& [id, managed] : windows_) {
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
        done &= request_remove_surface(managed.surface, remaining);
    }
    collect_closed();
    return done;
}

bool SdlWindowManager::request_remove_secondary_window(void* surface, std::chrono::milliseconds timeout) {
    const auto* managed = find_by_surface(surface);
    if (managed == nullptr || managed->is_main) return false;
    return request_remove_surface(surface, timeout);
}

bool SdlWindowManager::destroy_secondary_window(void* surface) {
    SDL_Window* window = nullptr;
    SDL_WindowID window_id = 0;
    bool acknowledged = false;
    for (const auto& [id, managed] : windows_) {
        if (managed.surface == surface && !managed.is_main) {
            window = managed.window;
            window_id = id;
            acknowledged = managed.removal_acknowledged;
            break;
        }
    }
    if (window == nullptr) {
        return false;
    }
    if (!acknowledged && !request_remove_secondary_window(surface)) {
        return false;
    }

    SDL_StopTextInput(window);
    SDL_DestroyWindow(window);
    windows_.erase(window_id);

    CFW_LOG_INFO("SdlWindowManager: secondary window destroyed (id={}, surface={})",
                 window_id, surface);
    return true;
}

}  // namespace Corona::Systems::UI
