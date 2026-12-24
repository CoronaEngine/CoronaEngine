#include <host/ui/ui_frame_runner.h>

#include <horizon/core/logging.h>
#include <memory/gpu_mem_ledger.h>
#include <host/ui/panel_manager.h>
#include <services/host_services/input_queue.h>
#include <host/ui/sdl/sdl_window_manager.h>
#include <host/ui/vulk/vulkan_backend.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "imgui/imgui_platform.h"
#include "input_mode.h"
#include <imgui.h>
#include <backends/imgui_impl_sdl3.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include <host/ui/display_config.h>

namespace Corona::Systems::UI {

// ============================================================================
// SDL, ImGui platform and Horizon renderer lifecycle.
// ============================================================================

bool initialize_sdl_ui(SDL_Window*& window, std::unique_ptr<VulkanBackend>& vulkan_backend) {
    // Panel content draws the preedit string. The OS still owns the candidate list.
    SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "composition");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        CFW_LOG_ERROR("Failed to initialize SDL: {}", SDL_GetError());
        return false;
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
    // The main panel is created from the live window size, so nothing resizes on frame one.
    const auto display = read_display_settings(desktop_width, desktop_height);
    const int initial_width = display.width;
    const int initial_height = display.height;
    if (usable_bounds.w > 0 && usable_bounds.h > 0) {
        initial_x = usable_bounds.x + (usable_bounds.w - initial_width) / 2;
        initial_y = usable_bounds.y + (usable_bounds.h - initial_height) / 2;
    }
    CFW_LOG_NOTICE("[UI] display {}x{} (source={})", initial_width, initial_height, display.source);

    window = SDL_CreateWindow("Corona Engine (Horizon)", initial_width, initial_height,
                              SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN);
    if (window == nullptr) {
        CFW_LOG_ERROR("Failed to create window: {}", SDL_GetError());
        SDL_Quit();
        return false;
    }

    SDL_SetWindowPosition(window, initial_x, initial_y);
    // 游戏模式不开启文本输入（否则中文输入法先吃掉按键，页面收不到 keydown）。
    if (!game_mode_enabled()) {
        SDL_StartTextInput(window);
    }

    // 记录系统物理内存总量（MiB→字节），供 GeometrySystem 作为 RAM 预算分母。
    // 在此处获取：UI 本就链接 SDL，避免让 geometry 依赖 SDL，且保持跨平台。
    Corona::Memory::system_ram_bytes().store(
        static_cast<std::uint64_t>(SDL_GetSystemRAM()) * 1024ull * 1024ull,
        std::memory_order_relaxed);

    // Adopt the main window into the window manager singleton so the frame runner can iterate
    // all windows (main + detached) and detach/redock commands can mutate the set.
    SdlWindowManager::instance().adopt_main_window(window);

    vulkan_backend = std::make_unique<VulkanBackend>(window);
    if (!vulkan_backend->initialize()) {
        CFW_LOG_ERROR("Failed to initialize Corona UI backend");
        SDL_DestroyWindow(window);
        window = nullptr;
        SDL_Quit();
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_ViewportsEnable;
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    static std::string layout_path;
    if (char* preferences = SDL_GetPrefPath("CoronaEngine", "Editor")) {
        layout_path = std::string(preferences) + "corona-docking.ini";
        SDL_free(preferences);
        io.IniFilename = layout_path.c_str();
    }
    ImGui::StyleColorsDark();
    ImGui::GetStyle().WindowRounding = 0;
    ImGui::GetStyle().Colors[ImGuiCol_WindowBg].w = 1;
#ifdef _WIN32
    // Native window titles use the same language as the Web panel metadata.
    if (GetFileAttributesW(L"C:\\Windows\\Fonts\\msyh.ttc") != INVALID_FILE_ATTRIBUTES)
        io.Fonts->AddFontFromFileTTF("C:/Windows/Fonts/msyh.ttc", 18, nullptr, io.Fonts->GetGlyphRangesChineseFull());
#endif
    if (!ImGui_ImplSDL3_InitForOther(window) || !vulkan_backend->initialize_imgui_renderer()) {
        CFW_LOG_ERROR("Failed to initialize ImGui platform/renderer");
        return false;
    }
    install_imgui_platform(*vulkan_backend);
    return true;
}

void shutdown_sdl_ui(SDL_Window*& window, std::unique_ptr<VulkanBackend>& vulkan_backend) {
    if (ImGui::GetCurrentContext()) {
        ImGui::DestroyPlatformWindows();
        retry_imgui_platform_retirement();
        if (imgui_platform_retirement_pending()) {
            CFW_LOG_ERROR("ImGui surface retirement pending; retaining SDL and renderer resources");
            return;
        }
        vulkan_backend->shutdown_imgui_renderer();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
    }
    // Retire secondary Display surfaces first, then release Vulkan image state, then destroy
    // their SDL windows. A failed acknowledgement leaves the window hidden and tracked.
    std::vector<void*> secondary_surfaces;
    SdlWindowManager::instance().for_each_window([&](const ManagedWindow& managed) {
        if (!managed.is_main && managed.surface != nullptr) secondary_surfaces.push_back(managed.surface);
    });
    bool all_drained = true;
    for (void* surface : secondary_surfaces) {
        if (SdlWindowManager::instance().request_remove_secondary_window(surface)) {
            if (vulkan_backend) vulkan_backend->unregister_surface(surface);
            all_drained = SdlWindowManager::instance().destroy_secondary_window(surface) && all_drained;
        } else {
            all_drained = false;
        }
    }
    void* main_surface = SdlWindowManager::instance().main_surface();
    if (main_surface != nullptr) {
        const bool ack = SdlWindowManager::instance().request_remove_surface(main_surface);
        all_drained = all_drained && ack;
        if (ack && vulkan_backend) vulkan_backend->unregister_surface(main_surface);
    }
    if (!all_drained) {
        CFW_LOG_ERROR("shutdown_sdl_ui: surface drain failed; retaining hidden windows and Vulkan resources");
        return;
    }

    if (vulkan_backend) {
        vulkan_backend->shutdown();
        vulkan_backend.reset();
    }

    if (window) {
        SDL_StopTextInput(window);
        SDL_DestroyWindow(window);
        window = nullptr;
    }

    SDL_Quit();
}


namespace {
std::string game_key_code(SDL_Keycode key) {
    if (key >= SDLK_A && key <= SDLK_Z) {
        return std::string("Key") + static_cast<char>('A' + (key - SDLK_A));
    }
    if (key >= SDLK_0 && key <= SDLK_9) {
        return std::string("Digit") + static_cast<char>('0' + (key - SDLK_0));
    }
    switch (key) {
        case SDLK_ESCAPE: return "Escape";
        case SDLK_SPACE: return "Space";
        case SDLK_RETURN: return "Enter";
        case SDLK_TAB: return "Tab";
        case SDLK_BACKSPACE: return "Backspace";
        case SDLK_DELETE: return "Delete";
        case SDLK_LEFT: return "ArrowLeft";
        case SDLK_RIGHT: return "ArrowRight";
        case SDLK_UP: return "ArrowUp";
        case SDLK_DOWN: return "ArrowDown";
        case SDLK_LSHIFT: return "ShiftLeft";
        case SDLK_RSHIFT: return "ShiftRight";
        case SDLK_LCTRL: return "ControlLeft";
        case SDLK_RCTRL: return "ControlRight";
        case SDLK_LALT: return "AltLeft";
        case SDLK_RALT: return "AltRight";
        default: return {};
    }
}

void enqueue_game_key(const SDL_Event& event) {
    auto code = game_key_code(event.key.key);
    if (code.empty()) return;
    Corona::Host::InputEvent input;
    input.kind = event.type == SDL_EVENT_KEY_DOWN ? "keyDown" : "keyUp";
    input.code = std::move(code);
    Corona::Host::enqueue_input_event(std::move(input));
}

void enqueue_game_mouse(const SDL_Event& event) {
    Corona::Host::InputEvent input;
    input.kind = "mouse";
    switch (event.type) {
        case SDL_EVENT_MOUSE_MOTION:
            input.event = "move";
            input.x = event.motion.x;
            input.y = event.motion.y;
            input.dx = event.motion.xrel;
            input.dy = event.motion.yrel;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            input.event = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? "down" : "up";
            input.x = event.button.x;
            input.y = event.button.y;
            switch (event.button.button) {
                case SDL_BUTTON_LEFT: input.button = "left"; break;
                case SDL_BUTTON_RIGHT: input.button = "right"; break;
                case SDL_BUTTON_MIDDLE: input.button = "middle"; break;
                case SDL_BUTTON_X1: input.button = "x1"; break;
                case SDL_BUTTON_X2: input.button = "x2"; break;
                default: input.button = "unknown"; break;
            }
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            input.event = "wheel";
            input.dx = event.wheel.x;
            input.dy = event.wheel.y;
            break;
        default:
            return;
    }
    Corona::Host::enqueue_input_event(std::move(input));
}

// Apply the side effects of the game input mode once per change: the Web page owns input
// in UI mode (cursor free, text input/IME on); gameplay locks the cursor and keeps SDL
// text input off so keys reach the queue unfiltered.
void apply_game_input_mode(SDL_Window* window, bool game, bool ui) {
    static bool applied = false;
    static bool applied_game = false;
    static bool applied_ui = false;
    if (applied && applied_game == game && applied_ui == ui) return;
    applied = true;
    applied_game = game;
    applied_ui = ui;
    if (!game || window == nullptr) return;
    if (ui) {
        SDL_SetWindowRelativeMouseMode(window, false);
        SDL_StartTextInput(window);
    } else {
        SDL_SetWindowRelativeMouseMode(window, true);
        SDL_StopTextInput(window);
    }
}

}  // namespace

void UiFrameRunner::sync_platform_input(PanelManager& panels) {
    // ImGui disables SDL auto-capture for native drag-and-drop. Enable it only
    // for panel presses, even before a drag reaches ImGui's movement threshold.
    if (mouse_captured_ != panels.input().has_capture()) {
        mouse_captured_ = panels.input().has_capture();
        SDL_SetHint(SDL_HINT_MOUSE_AUTO_CAPTURE, mouse_captured_ ? "1" : "0");
    }
    const auto* target = panels.input().focused_region();
    const auto next_window = target ? target->window : 0;
    const auto next_view = target ? target->view : Panels::ViewId{};
    if (text_window_ && (text_view_ != next_view || text_window_ != next_window)) {
        if (auto* previous = SDL_GetWindowFromID(text_window_)) {
            SDL_ClearComposition(previous);
            if (text_window_ != next_window) SDL_StopTextInput(previous);
        }
    }
    text_window_ = next_window;
    text_view_ = next_view;
    if (!target) return;

    auto* window = SDL_GetWindowFromID(text_window_);
    if (!window) return;
    if (!SDL_TextInputActive(window)) SDL_StartTextInput(window);
    for (const auto& [id, panel] : panels.panels()) {
        if (panel.view != text_view_) continue;
        const auto& caret = panel.ime_caret;
        SDL_Rect area{static_cast<int>(target->content.x) + caret.x,
                      static_cast<int>(target->content.y) + caret.y,
                      std::max(1, caret.width), std::max(1, caret.height)};
        SDL_SetTextInputArea(window, &area, 0);
        break;
    }
}

void UiFrameRunner::run_frame(UiFrameContext& context, bool present) {
    if (!context.running || !context.vulkan_backend || !context.panels) return;
    auto& panels = *context.panels;
    auto& input = panels.input();
    const bool game = game_mode_enabled();
    const int mode = Corona::Host::game_input_mode();
    const bool game_ui = game && mode != 0;
    const bool gameplay = game && !game_ui;
    const bool editor_play = !game && mode == 2;
    input.set_enabled(!gameplay);
    apply_game_input_mode(context.window, game, game_ui);
    if (gameplay) sync_platform_input(panels);

    SDL_Event event;
    // Leave the rest queued so a continuous input stream cannot starve presentation.
    constexpr int max_events = 256;
    for (int n = 0; n < max_events && SDL_PollEvent(&event); ++n) {
        if (event.type == SDL_EVENT_QUIT ||
            (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
             event.window.windowID == SDL_GetWindowID(context.window))) {
            *context.running = false;
        }
        if (gameplay || editor_play) {
            if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP)
                enqueue_game_key(event);
            else
                enqueue_game_mouse(event);
            // In editor Play the Stop button on the page must remain reachable.
            if (gameplay) continue;
        }

        // Route raw input before ImGui accumulates events for the next frame.
        const auto prior_focus = input.focused();
        input.route(event);
        if (prior_focus != input.focused() || mouse_captured_ != input.has_capture())
            sync_platform_input(panels);
        ImGui_ImplSDL3_ProcessEvent(&event);
    }

    // Consume notifications even when no frame is due yet.
    panels.poll_events();
    if (present && *context.running) {
        UiTextureRegistry::instance().collect();
        render_frame(context, game_ui);
    }
    sync_platform_input(panels);
}

}  // namespace Corona::Systems::UI
