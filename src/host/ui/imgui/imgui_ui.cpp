#include <horizon/core/logging.h>
#include <host/ui/ui_frame_runner.h>
#include <host/ui/vulk/vulkan_backend.h>
#include <host/ui/sdl/sdl_window_manager.h>
#include <host/ui/camera_viewport_manager.h>
#include <services/host_services/input_queue.h>
#include <core/shared_data_hub.h>
#include "imgui_platform.h"
#include "imgui_workspace.h"
#include "input_mode.h"
#include "cef/browser_manager.h"
#include "cef/cef_client.h"
#include "cef/cef_process.h"
#include "sdl/sdl_utils.h"
#include <imgui.h>
#include <imgui_internal.h> // DockBuilder default layout; pinned with the core library.
#include <backends/imgui_impl_sdl3.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

namespace Corona::Systems::UI {
namespace {
struct ContentRect {
    int tab_id;
    ImGuiID viewport;
    ImVec2 origin, size;
    bool hovered;
};
std::string window_name(const BrowserTab& tab) {
    if (tab.main_workspace) return kMainWorkspaceName;
    return (tab.panel_title.empty() ? tab.name : tab.panel_title) + "###Corona.Panel." +
        (tab.panel_id.empty() ? std::to_string(tab.tab_id) : tab.panel_id);
}
// A camera view renders at the host window's physical pixels, capped with the
// same 1080p-area policy the main viewport applies on the Web side. The display
// rect stays full-size, so a capped frame is upscaled rather than cropped.
constexpr int kMaxCameraViewRenderPixels = 1920 * 1080;
void cap_camera_view_render_extent(int& width, int& height) {
    if (width <= 0 || height <= 0) return;
    const auto pixels = static_cast<std::int64_t>(width) * static_cast<std::int64_t>(height);
    if (pixels <= kMaxCameraViewRenderPixels) return;
    const double ratio = std::sqrt(static_cast<double>(kMaxCameraViewRenderPixels) /
                                   static_cast<double>(pixels));
    width = std::max(1, static_cast<int>(std::lround(static_cast<double>(width) * ratio)));
    height = std::max(1, static_cast<int>(std::lround(static_cast<double>(height) * ratio)));
}
void set_visible(BrowserTab& tab, bool visible) {
    if (tab.cef_visible == visible || !tab.client) return;
    if (auto browser = tab.client->GetBrowser()) {
        browser->GetHost()->WasHidden(!visible);
        tab.cef_visible = visible;
    }
}
void request_close(BrowserTab& tab) {
    // The Web interface that owned the close-request handshake is gone.\r
    tab.open = false;
}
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

void UiFrameRunner::run_frame(UiFrameContext& context) {
    if (!context.running || !context.active_tab_id || !context.vulkan_backend) return;
    auto& manager = BrowserManager::instance();
    auto& io = ImGui::GetIO();
    const bool game = game_mode_enabled();
    const int input_mode = Corona::Host::game_input_mode();
    const bool game_ui = game && input_mode != 0;
    const bool editor_play = !game && input_mode == 2;
    const bool route_game = (game && !game_ui) || editor_play;
    apply_game_input_mode(context.window, game, game_ui);
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (!game || game_ui) ImGui_ImplSDL3_ProcessEvent(&event);
        if (event.type == SDL_EVENT_QUIT) {
            CFW_LOG_INFO("[UI] SDL quit event; stopping UI frames");
            *context.running = false;
        } else if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            const SDL_WindowID main_id = SDL_GetWindowID(context.window);
            CFW_LOG_INFO("[UI] close requested window={} main={}",
                         static_cast<unsigned>(event.window.windowID),
                         static_cast<unsigned>(main_id));
            if (event.window.windowID == main_id) {
                *context.running = false;
            }
        }
        if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
            if (auto* captured = manager.get_tab(captured_tab_); captured && captured->client)
                if (auto browser = captured->client->GetBrowser()) browser->GetHost()->SendCaptureLostEvent();
            focus_browser_tab_exclusively(-1);
            captured_tab_ = -1;
            *context.active_tab_id = -1;
        }
        if (route_game) {
            // Gameplay: the game owns input. Standalone games hide the Web page; editor
            // Play (mode 2) lets the page keep receiving input so Stop stays reachable.
            if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP) {
                enqueue_game_key(event);
            } else if (event.type == SDL_EVENT_MOUSE_MOTION ||
                       event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                       event.type == SDL_EVENT_MOUSE_BUTTON_UP ||
                       event.type == SDL_EVENT_MOUSE_WHEEL) {
                enqueue_game_mouse(event);
            }
            if (!editor_play) continue;
        }
        auto* active = manager.get_tab(*context.active_tab_id);
        if (!active || !active->cef_visible || !active->client) continue;
        // Keyboard/IME belongs to the focused content and its native window only.
        if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP) {
            if (event.key.windowID == active->platform_window_id) input_handler_.process_sdl_key_event(event);
        } else if (event.type == SDL_EVENT_TEXT_INPUT) {
            if (event.text.windowID == active->platform_window_id) input_handler_.process_sdl_text_event(event);
        } else if (event.type == SDL_EVENT_TEXT_EDITING) {
            if (event.edit.windowID == active->platform_window_id) input_handler_.process_sdl_ime_event(event);
        }
    }
    manager.update();
    retry_imgui_platform_retirement();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    auto* main_viewport = ImGui::GetMainViewport();
    dockspace_ = ImGui::GetID("Corona.Editor.Dockspace");
    if (!ImGui::DockBuilderGetNode(dockspace_)) {
        // The first-run skeleton: side and bottom zones the user can drop panels into.
        // Which panel lands where is the user's layout, remembered by ImGui.
        ImGui::DockBuilderAddNode(dockspace_, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(
            dockspace_, ImVec2(main_viewport->WorkSize.x,
                               main_viewport->WorkSize.y - 66.0f - 24.0f));
        auto center = dockspace_;
        ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.22f, nullptr, &center);
        ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.28f, nullptr, &center);
        ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.28f, nullptr, &center);
        ImGui::DockBuilderFinish(dockspace_);
    }
    draw_editor_dockspace(dockspace_, main_viewport);
    auto snapshot = manager.tabs_snapshot();
    std::sort(snapshot.begin(), snapshot.end(), [](auto a, auto b) { return a.tab_id < b.tab_id; });
    std::vector<ContentRect> contents;
    int main_tab_id = -1;
    for (auto [tab_id, tab] : snapshot) {
        if (!tab || !tab->open) {
            if (tab) set_visible(*tab, false);
            continue;
        }
        const bool main = tab->main_workspace;
        const auto name = window_name(*tab);
        ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar |
            ImGuiWindowFlags_NoScrollWithMouse;
        if (tab->camera_view) {
            // Display currently owns one optics layer per native surface. Match the old
            // implementation: camera windows cannot merge into another surface.
            flags |= ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBackground;
        }
        ImGuiWindowClass window_class;
        if (tab->camera_view) window_class.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge;
        ImGui::SetNextWindowClass(&window_class);
        if (!main && !tab->camera_view) {
            // Panels open below the HTML top/project bars and are dockable by dragging.
            ImGui::SetNextWindowPos(
                ImVec2(main_viewport->Pos.x + static_cast<float>(tab->initial_x),
                       main_viewport->Pos.y + static_cast<float>(tab->initial_y)),
                ImGuiCond_FirstUseEver);
        }
        if (!main && !tab->laid_out) {
            ImGui::SetNextWindowSize(ImVec2(static_cast<float>(std::max(tab->width, 320)),
                static_cast<float>(std::max(tab->height, 240))), ImGuiCond_FirstUseEver);
            if (tab->camera_view) {
                // A camera surface always opens in its own window at the rect the camera saved.
                ImGui::SetNextWindowDockID(0);
                ImGui::SetNextWindowPos(ImVec2(main_viewport->Pos.x + tab->initial_x,
                    main_viewport->Pos.y + tab->initial_y), ImGuiCond_FirstUseEver);
            }
            // Everything else stays wherever ImGui put it: a new window opens floating and
            // the layout saved in imgui.ini is what keeps it there.
            tab->laid_out = true;
        }
        bool open = true;
        bool visible;
        if (!main && tab->native_focus_requested) {
            ImGui::SetNextWindowFocus();
            *context.active_tab_id = tab_id;
            focus_browser_tab_exclusively(tab_id);
            tab->native_focus_requested = false;
        }
        if (main) {
            visible = begin_main_workspace();
        } else {
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            visible = ImGui::Begin(name.c_str(), &open, flags);
        }
        const auto origin = ImGui::GetCursorScreenPos();
        auto size = ImGui::GetContentRegionAvail();
        const bool usable = visible && size.x > 0 && size.y > 0;
        set_visible(*tab, usable);
        if (usable) {
            const int width = std::max(1, static_cast<int>(size.x));
            const int height = std::max(1, static_cast<int>(size.y));
            if (tab->width != width || tab->height != height) manager.resize_tab(tab_id, width, height);
            manager.update_texture(tab_id);
            if (is_valid_texture_id(tab->texture_id)) ImGui::Image(tab->texture_id, size);
            else ImGui::Dummy(size);
            contents.push_back({tab_id, ImGui::GetWindowViewport()->ID, origin, size, ImGui::IsItemHovered()});
            if (main) main_tab_id = tab_id;
        }
        if (main) end_main_workspace();
        else {
            ImGui::End();
            ImGui::PopStyleVar();
        }
        if (!open) request_close(*tab);
    }

    if (game && !game_ui) {
        // Gameplay owns input: release Web focus so no key is routed to the page.
        if (*context.active_tab_id >= 0) {
            *context.active_tab_id = -1;
            focus_browser_tab_exclusively(-1);
        }
        input_handler_.clear_pending_events();
        captured_tab_ = -1;
        hovered_tab_ = -1;
    } else {
        if (game_ui && *context.active_tab_id < 0 && main_tab_id >= 0) {
            // Entering UI mode: the page needs tab focus to receive keys.
            *context.active_tab_id = main_tab_id;
            focus_browser_tab_exclusively(main_tab_id);
        }
        // Input ownership is decided from the visible content item, not WantCaptureMouse:
        // ImGui also reports capture for a Web image. A press keeps its original browser
        // until release, even when the pointer leaves the item/window.
        int hit = -1;
        for (const auto& content : contents) if (content.hovered) hit = content.tab_id;
        // The dock host covers the content area, so the full-window CEF image is not the
        // topmost ImGui item even where no panel is. Any empty point still belongs to the
        // main workspace: otherwise camera drag/scroll never reaches the Web viewport.
        if (hit < 0 && main_tab_id >= 0) hit = main_tab_id;
        bool clicked = false;
        for (int button = 0; button < 3; ++button) clicked |= ImGui::IsMouseClicked(button);
        if (clicked && captured_tab_ < 0) {
            captured_tab_ = hit;
            *context.active_tab_id = hit;
            focus_browser_tab_exclusively(hit);
        }
        const int target = captured_tab_ >= 0 ? captured_tab_ : hit;
        for (const auto& content : contents) {
            auto* tab = manager.get_tab(content.tab_id);
            if (!tab || !tab->client) continue;
            auto browser = tab->client->GetBrowser();
            if (!browser) continue;
            const auto modifiers = MouseUtils::make_modifiers(io.MouseDown[0], io.MouseDown[1], io.KeyShift, io.KeyCtrl, io.KeyAlt);
            auto mouse = MouseUtils::create_mouse_event_ex(io.MousePos.x, io.MousePos.y,
                content.origin.x, content.origin.y, modifiers);
            if (content.tab_id == hovered_tab_ && content.tab_id != target)
                browser->GetHost()->SendMouseMoveEvent(mouse, true);
            if (content.tab_id != target) continue;
            browser->GetHost()->SendMouseMoveEvent(mouse, false);
            constexpr CefBrowserHost::MouseButtonType buttons[] = {MBT_LEFT, MBT_RIGHT, MBT_MIDDLE};
            for (int button = 0; button < 3; ++button) {
                if (ImGui::IsMouseClicked(button)) browser->GetHost()->SendMouseClickEvent(mouse, buttons[button], false, io.MouseClickedCount[button]);
                if (ImGui::IsMouseReleased(button)) browser->GetHost()->SendMouseClickEvent(mouse, buttons[button], true, io.MouseClickedCount[button]);
            }
            if (io.MouseWheel || io.MouseWheelH)
                browser->GetHost()->SendMouseWheelEvent(mouse, static_cast<int>(io.MouseWheelH * 120), static_cast<int>(io.MouseWheel * 120));
        }
        hovered_tab_ = target;
        if (!io.MouseDown[0] && !io.MouseDown[1] && !io.MouseDown[2]) captured_tab_ = -1;
        if (auto* active = manager.get_tab(*context.active_tab_id); active && active->cef_visible && active->client) {
            if (auto browser = active->client->GetBrowser()) input_handler_.send_key_events_to_browser(browser);
        }
        input_handler_.clear_pending_events();
    }

    ImGui::Render();
    ImGui::UpdatePlatformWindows();
    // Platform handles become available here, including a viewport created this frame.
    for (const auto& content : contents) {
        auto* tab = manager.get_tab(content.tab_id);
        auto* viewport = ImGui::FindViewportByID(content.viewport);
        if (!tab || !viewport || !viewport->PlatformHandle) continue;
        const auto id = static_cast<SDL_WindowID>(reinterpret_cast<std::uintptr_t>(viewport->PlatformHandle));
        auto* window = SDL_GetWindowFromID(id);
        const auto surface = native_surface_from_sdl_window(window);
        tab->platform_window_id = id;
        tab->platform_handle_raw = surface;
        int logical_w = 1, logical_h = 1, pixel_w = 1, pixel_h = 1;
        SDL_GetWindowSize(window, &logical_w, &logical_h);
        SDL_GetWindowSizeInPixels(window, &pixel_w, &pixel_h);
        const float sx = static_cast<float>(pixel_w) / std::max(1, logical_w);
        const float sy = static_cast<float>(pixel_h) / std::max(1, logical_h);
        const int x = static_cast<int>((content.origin.x - viewport->Pos.x) * sx);
        const int y = static_cast<int>((content.origin.y - viewport->Pos.y) * sy);
        int screen_x = static_cast<int>(content.origin.x), screen_y = static_cast<int>(content.origin.y);
#ifdef _WIN32
        POINT point{x, y};
        ClientToScreen(static_cast<HWND>(surface), &point);
        screen_x = point.x; screen_y = point.y;
#endif
        {
            std::lock_guard lock(tab->mutex);
            tab->content_screen_x = screen_x;
            tab->content_screen_y = screen_y;
            tab->content_screen_scale = sx;
        }
        if ((!game || game_ui) && content.tab_id == *context.active_tab_id) {
            SDL_StartTextInput(window);
            CefRect caret;
            { std::lock_guard lock(tab->mutex); caret = tab->ime_caret; }
            SDL_Rect area{static_cast<int>(content.origin.x - viewport->Pos.x) + caret.x,
                static_cast<int>(content.origin.y - viewport->Pos.y) + caret.y,
                std::max(1, caret.width), std::max(1, caret.height)};
            SDL_SetTextInputArea(window, &area, 0);
        }
        if (tab->camera_view) {
            // The native camera frame follows the window's physical pixels. The
            // Web side no longer owns this size: it only resizes the window.
            const int pixel_width = std::max(1, static_cast<int>(std::lround(content.size.x * sx)));
            const int pixel_height = std::max(1, static_cast<int>(std::lround(content.size.y * sy)));
            int render_width = pixel_width, render_height = pixel_height;
            cap_camera_view_render_extent(render_width, render_height);
            CameraViewportManager::instance().bind_surface(content.tab_id, surface, x, y, render_width, render_height);
            CameraViewportManager::instance().update_layout(content.tab_id, x, y, pixel_width, pixel_height);
        }
        if (tab->web_camera_handle && tab->web_camera_width > 0) {
            // The DOM rectangle is also the picking coordinate boundary.
            // Use it for the main view too, rather than stretching its image
            // across a different native-window rectangle.
            Corona::CameraStateUpdateCommand command{};
            command.camera_handle = tab->web_camera_handle;
            command.fields = Corona::CameraStateUpdateField::Viewport;
            command.surface = surface;
            command.view_open = false;
            command.view_x = x + static_cast<int>(tab->web_camera_x * sx);
            command.view_y = y + static_cast<int>(tab->web_camera_y * sy);
            command.view_width = std::max(1, static_cast<int>(tab->web_camera_width * sx));
            command.view_height = std::max(1, static_cast<int>(tab->web_camera_height * sy));
            command.render_width = std::max(1, static_cast<int>(tab->web_camera_render_width * sx));
            command.render_height = std::max(1, static_cast<int>(tab->web_camera_render_height * sy));
            command.authority = tab->web_camera_authority;
            SharedDataHub::instance().enqueue_camera_state_update(std::move(command));
        }
    }
    render_imgui_platform_windows(*context.vulkan_backend);
    for (auto [tab_id, tab] : manager.tabs_snapshot()) {
        if (tab && !tab->open) {
            if (*context.active_tab_id == tab_id) *context.active_tab_id = -1;
            if (captured_tab_ == tab_id) captured_tab_ = -1;
            manager.remove_tab(tab_id);
        }
    }
}
}