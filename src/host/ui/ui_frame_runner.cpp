#include <host/ui/ui_frame_runner.h>

#include <horizon/core/logging.h>
#include <host/ui/panel_manager.h>
#include <services/host_services/input_queue.h>
#include <host/ui/sdl/sdl_window_manager.h>

#include <algorithm>
#include <string>

#include "input_mode.h"

namespace Corona::Systems::UI {

bool initialize_sdl_ui(SDL_Window*& window) {
    auto& manager = SdlWindowManager::instance();
    window = manager.create_main_window();
    if (!window) return false;
    if (manager.adopt_main_window(window)) return true;
    manager.destroy_main_window(window);
    return false;
}

void shutdown_sdl_ui(SDL_Window*& window) {
    auto& manager = SdlWindowManager::instance();
    if (auto* surface = manager.main_surface(); surface && !manager.request_remove_surface(surface)) {
        CFW_LOG_ERROR("Retaining SDL window pending Display retirement");
        return;
    }
    manager.destroy_main_window(window);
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

void UiFrameRunner::sync_workspace(UiFrameContext& context, bool game_ui) {
    const auto geometry = SdlWindowManager::instance().refresh_main_geometry();
    auto& manager = *context.panels;
    auto& input = manager.input();
    const auto* workspace = manager.workspace();
    if (!workspace || !manager.sync_geometry(geometry.drawable(), geometry.workspace_geometry())) {
        input.set_workspace(std::nullopt);
        return;
    }
    input.set_workspace(geometry.workspace_region(workspace->view));
    if (game_ui && !input.focused() && SDL_GetKeyboardFocus() == context.window)
        input.focus(workspace->view);
}

void UiFrameRunner::sync_platform_input(PanelManager& panels) {
    // Keep routing drags to the pressed view across the native client edge.
    if (mouse_captured_ != panels.input().has_capture()) {
        mouse_captured_ = panels.input().has_capture();
        SDL_CaptureMouse(mouse_captured_);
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
    if (const auto* workspace = panels.workspace(); workspace && workspace->view == text_view_) {
        const auto& caret = workspace->ime_caret;
        SDL_Rect area{static_cast<int>(target->content.x) + caret.x,
                      static_cast<int>(target->content.y) + caret.y,
                      std::max(1, caret.width), std::max(1, caret.height)};
        SDL_SetTextInputArea(window, &area, 0);
    }
}

void UiFrameRunner::run_frame(UiFrameContext& context) {
    if (!context.running || !context.window || !context.panels) return;
    auto& panels = *context.panels;
    auto& input = panels.input();
    const bool game = game_mode_enabled();
    const int mode = Corona::Host::game_input_mode();
    const bool game_ui = game && mode != 0;
    const bool gameplay = game && !game_ui;
    const bool editor_play = !game && mode == 2;
    input.set_enabled(!gameplay);
    apply_game_input_mode(context.window, game, game_ui);
    sync_workspace(context, game_ui);
    sync_platform_input(panels);

    SDL_Event event;
    // Leave the rest queued so a continuous input stream cannot starve presentation.
    constexpr int max_events = 256;
    for (int n = 0; n < max_events && SDL_PollEvent(&event); ++n) {
        if (event.type == SDL_EVENT_QUIT ||
            (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
             event.window.windowID == SDL_GetWindowID(context.window))) {
            *context.running = false;
        }
        // Update geometry before any later pointer/IME event in this batch,
        // including iterations where no renderer runs.
        if (event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST &&
            event.window.windowID == SDL_GetWindowID(context.window)) {
            sync_workspace(context, game_ui);
        }
        if (gameplay || editor_play) {
            if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP)
                enqueue_game_key(event);
            else
                enqueue_game_mouse(event);
            // In editor Play the Stop button on the page must remain reachable.
            if (gameplay) continue;
        }

        const auto prior_focus = input.focused();
        input.route(event);
        if (prior_focus != input.focused() || mouse_captured_ != input.has_capture())
            sync_platform_input(panels);
    }

    if (!panels.poll_events()) *context.running = false;
    sync_platform_input(panels);
}

}  // namespace Corona::Systems::UI
