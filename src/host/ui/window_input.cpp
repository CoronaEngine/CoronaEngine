#include "window_input.h"

#include "input_mode.h"
#include "sdl/sdl_utils.h"
#include "sdl/sdl_window_manager.h"
#include <services/host_services/input_queue.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace Corona::Systems::UI {
namespace {
std::string game_key_code(SDL_Keycode key) {
    if (key >= SDLK_A && key <= SDLK_Z) {
        return std::string("Key") + static_cast<char>('A' + (key - SDLK_A));
    }
    if (key >= SDLK_0 && key <= SDLK_9) {
        return std::string("Digit") + static_cast<char>('0' + (key - SDLK_0));
    }
    if (key >= SDLK_F1 && key <= SDLK_F12) return "F" + std::to_string(key - SDLK_F1 + 1);
    if (key >= SDLK_F13 && key <= SDLK_F24) return "F" + std::to_string(key - SDLK_F13 + 13);
    if (key >= SDLK_KP_1 && key <= SDLK_KP_9) return "Numpad" + std::to_string(key - SDLK_KP_1 + 1);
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
        case SDLK_LGUI: return "MetaLeft";
        case SDLK_RGUI: return "MetaRight";
        case SDLK_CAPSLOCK: return "CapsLock";
        case SDLK_NUMLOCKCLEAR: return "NumLock";
        case SDLK_SCROLLLOCK: return "ScrollLock";
        case SDLK_PRINTSCREEN: return "PrintScreen";
        case SDLK_PAUSE: return "Pause";
        case SDLK_INSERT: return "Insert";
        case SDLK_HOME: return "Home";
        case SDLK_END: return "End";
        case SDLK_PAGEUP: return "PageUp";
        case SDLK_PAGEDOWN: return "PageDown";
        case SDLK_APPLICATION: return "ContextMenu";
        case SDLK_GRAVE: return "Backquote";
        case SDLK_MINUS: return "Minus";
        case SDLK_EQUALS: return "Equal";
        case SDLK_LEFTBRACKET: return "BracketLeft";
        case SDLK_RIGHTBRACKET: return "BracketRight";
        case SDLK_BACKSLASH: return "Backslash";
        case SDLK_SEMICOLON: return "Semicolon";
        case SDLK_APOSTROPHE: return "Quote";
        case SDLK_COMMA: return "Comma";
        case SDLK_PERIOD: return "Period";
        case SDLK_SLASH: return "Slash";
        case SDLK_KP_0: return "Numpad0";
        case SDLK_KP_DIVIDE: return "NumpadDivide";
        case SDLK_KP_MULTIPLY: return "NumpadMultiply";
        case SDLK_KP_MINUS: return "NumpadSubtract";
        case SDLK_KP_PLUS: return "NumpadAdd";
        case SDLK_KP_ENTER: return "NumpadEnter";
        case SDLK_KP_PERIOD: return "NumpadDecimal";
        case SDLK_KP_EQUALS: return "NumpadEqual";
        case SDLK_KP_COMMA: return "NumpadComma";
        default: return {};
    }
}

void enqueue_game_key(const SDL_Event& event) {
    // OS text repeat belongs to the UI. Gameplay receives transitions only.
    if (event.type == SDL_EVENT_KEY_DOWN && event.key.repeat) return;
    auto code = game_key_code(event.key.key);
    if (code.empty() && event.key.scancode != SDL_SCANCODE_UNKNOWN)
        code = "Scan" + std::to_string(event.key.scancode);
    if (code.empty()) return;
    Corona::Host::InputEvent input;
    input.kind = event.type == SDL_EVENT_KEY_DOWN ? "keyDown" : "keyUp";
    input.code = std::move(code);
    input.key = SDL_GetKeyName(event.key.key);
    if (event.key.scancode != SDL_SCANCODE_UNKNOWN) {
        input.scancode_id = static_cast<unsigned>(event.key.scancode);
        input.scancode = SDL_GetScancodeName(event.key.scancode);
        if (input.scancode.empty()) input.scancode = "Scan" + std::to_string(input.scancode_id);
    }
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
        case SDL_EVENT_MOUSE_WHEEL: {
            const double direction = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0 : 1.0;
            input.event = "wheel";
            input.x = event.wheel.mouse_x;
            input.y = event.wheel.mouse_y;
            input.dx = direction * event.wheel.x;
            input.dy = direction * event.wheel.y;
            break;
        }
        default:
            return;
    }
    Corona::Host::enqueue_input_event(std::move(input));
}

}  // namespace

SDL_WindowID event_window_id(const SDL_Event& event) {
    if (event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST)
        return event.window.windowID;
    switch (event.type) {
        case SDL_EVENT_MOUSE_MOTION: return event.motion.windowID;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: return event.button.windowID;
        case SDL_EVENT_MOUSE_WHEEL: return event.wheel.windowID;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: return event.key.windowID;
        case SDL_EVENT_TEXT_INPUT: return event.text.windowID;
        case SDL_EVENT_TEXT_EDITING: return event.edit.windowID;
        default: return 0;
    }
}

bool WindowInputRouter::send(WindowKey key, const WindowInput::Input& input) {
    auto& events = WindowEvents::instance();
    if (events.input(key, input)) return true;
    // A rejected gesture must not leave a held button, key or pre-edit.
    if (captured_ == key) {
        captured_ = {};
        buttons_ = 0;
        events.input(key, WindowInput::CaptureLost{});
    }
    if (hovered_ == key) hovered_ = {};
    if (focused_ == key) focused_ = {};
    events.input(key, WindowInput::Focus{false});
    return false;
}

void WindowInputRouter::leave() {
    if (hovered_) send(std::exchange(hovered_, {}), WindowInput::MouseMove{last_mouse_, true});
}

void WindowInputRouter::release(WindowKey key) {
    if (!key) return;
    if (game_text_window_ == key) game_text_window_ = {};
    if (key == captured_) {
        buttons_ = 0;
        captured_ = {};
        send(key, WindowInput::CaptureLost{});
    }
    if (key == hovered_) leave();
    if (key == focused_) {
        focused_ = {};
        send(key, WindowInput::Focus{false});
    }
    if (auto* window = SdlWindowManager::instance().find(key)) window->modifiers = SDL_KMOD_NONE;
    sync_platform();
}

void WindowInputRouter::focus(WindowKey key) {
    if (focused_ == key) return;
    if (focused_) release(focused_);
    if (key && send(key, WindowInput::Focus{true})) focused_ = key;
    sync_platform();
}

void WindowInputRouter::begin_batch(SDL_Window* primary) {
    const bool game = game_mode_enabled();
    const auto mode = Host::game_input_mode();
    editor_play_ = !game && mode == 2;
    const bool gameplay = game && mode == 0;
    auto& windows = SdlWindowManager::instance();
    if (gameplay != gameplay_) {
        gameplay_ = gameplay;
        if (auto* main = windows.find(SDL_GetWindowID(primary))) release(main->key());
        SDL_SetWindowRelativeMouseMode(primary, gameplay);
        if (gameplay) SDL_StopTextInput(primary);
    }
    if (focused_) {
        const auto* owner = windows.find(focused_);
        if (!owner || owner->removal || !owner->geometry.drawable()) release(focused_);
    }
    if (game && !gameplay && !focused_ && SDL_GetKeyboardFocus() == primary)
        if (auto* main = windows.find(SDL_GetWindowID(primary)); main && !main->removal) focus(main->key());
    // Apply script requests on the SDL thread, without taking keyboard focus.
    game_text_window_ = {};
    if ((gameplay_ || editor_play_) && Host::game_text_input() && primary &&
        SDL_GetKeyboardFocus() == primary) {
        if (auto* main = windows.find(SDL_GetWindowID(primary)); main && !main->removal)
            game_text_window_ = main->key();
    }
    if (text_window_ != text_owner()) sync_platform();
}

void WindowInputRouter::pointer(const ManagedWindow& source, const SDL_Event& event) {
    using namespace WindowInput;
    const bool down = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
    const bool up = event.type == SDL_EVENT_MOUSE_BUTTON_UP;
    if (!captured_ && event.type == SDL_EVENT_MOUSE_MOTION && event.motion.state) {
        leave(); // Gesture started on native chrome.
        return;
    }
    auto* target = SdlWindowManager::instance().find(captured_ ? captured_ : source.key());
    if (!target || target->removal || !target->geometry.drawable()) {
        if (captured_) release(captured_);
        return;
    }
    SDL_FPoint point{};
    MouseButton button{};
    SDL_MouseButtonFlags mask{};
    if (down || up) {
        point = {event.button.x, event.button.y};
        switch (event.button.button) {
            case SDL_BUTTON_LEFT: button = MouseButton::Left; break;
            case SDL_BUTTON_RIGHT: button = MouseButton::Right; break;
            case SDL_BUTTON_MIDDLE: button = MouseButton::Middle; break;
            default: return;
        }
        mask = SDL_BUTTON_MASK(event.button.button);
        if (up && !(buttons_ & mask)) return;
    } else if (event.type == SDL_EVENT_MOUSE_WHEEL) {
        point = {event.wheel.mouse_x, event.wheel.mouse_y};
    } else {
        point = {event.motion.x, event.motion.y};
    }
    const auto& dst = target->geometry;
    const auto key = target->key();
    if (source.key() != key) {
        const auto& src = source.geometry;
        if (!src.drawable()) { release(key); return; }
        point = map_pointer(point, src, dst);
    }
    const bool inside = point.x >= 0 && point.y >= 0 && point.x < dst.width && point.y < dst.height;
    if (!captured_ && !inside) { leave(); return; }
    if (hovered_ != key) leave();
    if (down && !captured_) {
        focus(key);
        if (focused_ != key) return;
    }
    if (down) {
        captured_ = key;
        buttons_ |= mask;
    }
    if (up) buttons_ &= ~mask;
    last_mouse_ = {static_cast<int>(std::floor(point.x)), static_cast<int>(std::floor(point.y)),
                   translate_modifiers(target->modifiers, buttons_)};
    if (hovered_ != key || event.type == SDL_EVENT_MOUSE_MOTION) {
        if (!send(key, MouseMove{last_mouse_})) return;
        hovered_ = key;
    }
    if (down || up) {
        send(key, MouseClick{last_mouse_, button, up, std::max(1, int(event.button.clicks))});
        if (up && !buttons_) {
            captured_ = {};
            if (!inside) leave();
        }
    } else if (event.type == SDL_EVENT_MOUSE_WHEEL) {
        const auto step = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -120.f : 120.f;
        send(key, MouseWheel{last_mouse_, static_cast<int>(std::lround(event.wheel.x * step)),
                            static_cast<int>(std::lround(event.wheel.y * step))});
    }
}

void WindowInputRouter::route(ManagedWindow& window, const SDL_Event& event) {
    const auto key = window.key();
    if (window.removal || event_window_id(event) != key.id) return;
    switch (event.type) {
        case SDL_EVENT_WINDOW_FOCUS_LOST:
        case SDL_EVENT_WINDOW_MINIMIZED:
        case SDL_EVENT_WINDOW_HIDDEN:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            if (window.is_main && (gameplay_ || editor_play_)) {
                Host::InputEvent reset;
                reset.kind = "reset";
                Host::enqueue_input_event(std::move(reset));
            }
            release(key);
            return;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            if (hovered_ == key && !captured_) leave();
            return;
    }
    if (!window.geometry.drawable()) return;
    // Only the designated primary reaches the gameplay queue. In editor Play
    // mode the same input still reaches the window's Stop control.
    const bool pointer_event = event.type == SDL_EVENT_MOUSE_MOTION || event.type == SDL_EVENT_MOUSE_WHEEL ||
                               event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP;
    const bool captured_elsewhere = pointer_event && captured_ && captured_ != key;
    if (window.is_main && !captured_elsewhere && (gameplay_ || editor_play_)) {
        if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP)
            enqueue_game_key(event);
        else if (event.type == SDL_EVENT_TEXT_INPUT && Host::game_text_input()) {
            if (event.text.text && *event.text.text) {
                Host::InputEvent input;
                input.kind = "text";
                input.text = event.text.text;
                Host::enqueue_input_event(std::move(input));
            }
        } else
            enqueue_game_mouse(event);
        if (gameplay_) return;
    }
    switch (event.type) {
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            focus(key);
            break;
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
        case SDL_EVENT_MOUSE_WHEEL:
            pointer(window, event);
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            window.modifiers = event.key.mod;
            [[fallthrough]];
        case SDL_EVENT_TEXT_INPUT:
        case SDL_EVENT_TEXT_EDITING:
            if (focused_ == key)
                if (auto value = translate_sdl_input(event, window.window_id)) send(key, *value);
            break;
    }
    if (text_owner() != text_window_ || capture_applied_ != bool(captured_)) sync_platform();
}

void WindowInputRouter::sync_platform() {
    auto& windows = SdlWindowManager::instance();
    if (capture_applied_ != bool(captured_)) {
        capture_applied_ = bool(captured_);
        SDL_CaptureMouse(capture_applied_);
    }
    if (text_window_ != text_owner()) {
        if (auto* old = windows.find(text_window_)) {
            SDL_ClearComposition(old->window);
            SDL_StopTextInput(old->window);
        }
        text_window_ = text_owner();
    }
    if (const auto* text = windows.find(text_window_); text && !text->removal) {
        if (!SDL_TextInputActive(text->window)) SDL_StartTextInput(text->window);
        const auto& caret = text->caret;
        const SDL_Rect area{caret.x, caret.y, std::max(1, caret.width), std::max(1, caret.height)};
        SDL_SetTextInputArea(text->window, &area, 0);
    }
    using WindowInput::Cursor;
    const auto* mouse = windows.find(hovered_);
    const auto next = mouse && !mouse->removal ? mouse->cursor : Cursor::Default;
    if (cursor_kind_ == next) return;
    if (next == Cursor::Hidden) SDL_HideCursor();
    else {
        if (cursor_kind_ == Cursor::Hidden) SDL_ShowCursor();
        auto kind = SDL_SYSTEM_CURSOR_DEFAULT;
        switch (next) {
            case Cursor::Text: kind = SDL_SYSTEM_CURSOR_TEXT; break;
            case Cursor::Link: kind = SDL_SYSTEM_CURSOR_POINTER; break;
            case Cursor::Move: kind = SDL_SYSTEM_CURSOR_MOVE; break;
            case Cursor::Crosshair: kind = SDL_SYSTEM_CURSOR_CROSSHAIR; break;
            case Cursor::Wait: kind = SDL_SYSTEM_CURSOR_WAIT; break;
            case Cursor::ResizeEW: kind = SDL_SYSTEM_CURSOR_EW_RESIZE; break;
            case Cursor::ResizeNS: kind = SDL_SYSTEM_CURSOR_NS_RESIZE; break;
            default: break;
        }
        auto* cursor = next == Cursor::Default ? nullptr : SDL_CreateSystemCursor(kind);
        SDL_SetCursor(cursor ? cursor : SDL_GetDefaultCursor());
        if (cursor_) SDL_DestroyCursor(cursor_);
        cursor_ = cursor;
    }
    cursor_kind_ = next;
}

void WindowInputRouter::reset() {
    game_text_window_ = {};
    if (captured_) release(captured_);
    if (focused_) release(focused_);
    leave();
    sync_platform();
    if (cursor_) SDL_DestroyCursor(std::exchange(cursor_, nullptr));
}

}  // namespace Corona::Systems::UI
