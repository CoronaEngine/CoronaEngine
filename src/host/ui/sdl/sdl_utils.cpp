#include "sdl_utils.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace Corona::Systems::UI {
namespace {

int convert_sdl_key_code_to_windows(int sdl_key) {
    if (sdl_key >= SDLK_A && sdl_key <= SDLK_Z) {
        return 0x41 + (sdl_key - SDLK_A);
    }

    if (sdl_key >= SDLK_0 && sdl_key <= SDLK_9) {
        return 0x30 + (sdl_key - SDLK_0);
    }

    switch (sdl_key) {
        case SDLK_RETURN:
            return 0x0D;
        case SDLK_GRAVE:
            return 0xC0;
        case SDLK_MINUS:
            return 0xBD;
        case SDLK_EQUALS:
            return 0xBB;
        case SDLK_LEFTBRACKET:
            return 0xDB;
        case SDLK_RIGHTBRACKET:
            return 0xDD;
        case SDLK_BACKSLASH:
            return 0xDC;
        case SDLK_SEMICOLON:
            return 0xBA;
        case SDLK_APOSTROPHE:
            return 0xDE;
        case SDLK_COMMA:
            return 0xBC;
        case SDLK_PERIOD:
            return 0xBE;
        case SDLK_SLASH:
            return 0xBF;
        case SDLK_LEFT:
            return 0x25;
        case SDLK_UP:
            return 0x26;
        case SDLK_RIGHT:
            return 0x27;
        case SDLK_DOWN:
            return 0x28;
        case SDLK_HOME:
            return 0x24;
        case SDLK_END:
            return 0x23;
        case SDLK_PAGEUP:
            return 0x21;
        case SDLK_PAGEDOWN:
            return 0x22;
        case SDLK_INSERT:
            return 0x2D;
        case SDLK_DELETE:
            return 0x2E;
        case SDLK_BACKSPACE:
            return 0x08;
        case SDLK_TAB:
            return 0x09;
        case SDLK_ESCAPE:
            return 0x1B;
        case SDLK_SPACE:
            return 0x20;
        case SDLK_LSHIFT:
            return 0xA0;
        case SDLK_RSHIFT:
            return 0xA1;
        case SDLK_LCTRL:
            return 0xA2;
        case SDLK_RCTRL:
            return 0xA3;
        case SDLK_LALT:
            return 0xA4;
        case SDLK_RALT:
            return 0xA5;
        case SDLK_LGUI:
            return 0x5B;
        case SDLK_RGUI:
            return 0x5C;
        case SDLK_CAPSLOCK:
            return 0x14;
        case SDLK_NUMLOCKCLEAR:
            return 0x90;
        case SDLK_KP_0:
            return 0x60;
        case SDLK_KP_1:
            return 0x61;
        case SDLK_KP_2:
            return 0x62;
        case SDLK_KP_3:
            return 0x63;
        case SDLK_KP_4:
            return 0x64;
        case SDLK_KP_5:
            return 0x65;
        case SDLK_KP_6:
            return 0x66;
        case SDLK_KP_7:
            return 0x67;
        case SDLK_KP_8:
            return 0x68;
        case SDLK_KP_9:
            return 0x69;
        case SDLK_KP_MULTIPLY:
            return 0x6A;
        case SDLK_KP_PLUS:
            return 0x6B;
        case SDLK_KP_MINUS:
            return 0x6D;
        case SDLK_KP_DECIMAL:
            return 0x6E;
        case SDLK_KP_DIVIDE:
            return 0x6F;
        case SDLK_KP_ENTER:
            return 0x0D;
        case SDLK_F1:
            return 0x70;
        case SDLK_F2:
            return 0x71;
        case SDLK_F3:
            return 0x72;
        case SDLK_F4:
            return 0x73;
        case SDLK_F5:
            return 0x74;
        case SDLK_F6:
            return 0x75;
        case SDLK_F7:
            return 0x76;
        case SDLK_F8:
            return 0x77;
        case SDLK_F9:
            return 0x78;
        case SDLK_F10:
            return 0x79;
        case SDLK_F11:
            return 0x7A;
        case SDLK_F12:
            return 0x7B;
        default:
            return sdl_key;
    }
}

#ifdef _WIN32
bool is_extended_windows_key(int windows_key_code) {
    switch (windows_key_code) {
        case VK_LEFT:
        case VK_UP:
        case VK_RIGHT:
        case VK_DOWN:
        case VK_PRIOR:
        case VK_NEXT:
        case VK_END:
        case VK_HOME:
        case VK_INSERT:
        case VK_DELETE:
        case VK_DIVIDE:
        case VK_RCONTROL:
        case VK_RMENU:
            return true;
        default:
            return false;
    }
}

int make_windows_native_key_code(int windows_key_code, bool pressed, bool repeat) {
    const UINT scan_code = MapVirtualKeyW(
        static_cast<UINT>(windows_key_code), MAPVK_VK_TO_VSC);
    int native_key_code = 1 | (static_cast<int>(scan_code) << 16);
    if (is_extended_windows_key(windows_key_code)) {
        native_key_code |= 1 << 24;
    }
    if (repeat || !pressed) native_key_code |= 1 << 30;  // Was down before this message.
    if (!pressed) native_key_code |= static_cast<int>(0x80000000u);
    return native_key_code;
}
#endif

WindowInput::Key translate_key(const SDL_Event& event) {
    const bool pressed = event.type == SDL_EVENT_KEY_DOWN;
    const bool repeat = pressed && event.key.repeat;
    const int key = convert_sdl_key_code_to_windows(static_cast<int>(event.key.key));
#ifdef _WIN32
    const int native_code = make_windows_native_key_code(key, pressed, repeat);
    constexpr char16_t character = 0;
#else
    const int native_code = static_cast<int>(event.key.scancode);
    const auto character = static_cast<char16_t>(event.key.key);
#endif
    return {key, native_code, character, translate_modifiers(event.key.mod), pressed, repeat};
}

}  // namespace

WindowInput::Modifiers translate_modifiers(SDL_Keymod mod, SDL_MouseButtonFlags buttons) {
    return {
        .shift = (mod & SDL_KMOD_SHIFT) != 0,
        .control = (mod & SDL_KMOD_CTRL) != 0,
        .alt = (mod & SDL_KMOD_ALT) != 0,
        .command = (mod & SDL_KMOD_GUI) != 0,
        .caps_lock = (mod & SDL_KMOD_CAPS) != 0,
        .num_lock = (mod & SDL_KMOD_NUM) != 0,
        .left = (buttons & SDL_BUTTON_LMASK) != 0,
        .right = (buttons & SDL_BUTTON_RMASK) != 0,
        .middle = (buttons & SDL_BUTTON_MMASK) != 0,
    };
}

std::optional<WindowInput::Input> translate_sdl_input(const SDL_Event& event, SDL_WindowID window) {
    switch (event.type) {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            if (event.key.windowID == window) return translate_key(event);
            break;
        case SDL_EVENT_TEXT_INPUT:
            if (event.text.windowID == window && event.text.text && *event.text.text) {
                return WindowInput::Text{event.text.text};
            }
            break;
        case SDL_EVENT_TEXT_EDITING:
            if (event.edit.windowID == window) {
                WindowInput::Composition edit{event.edit.text ? event.edit.text : "", event.edit.start, event.edit.length};
#ifdef _WIN32
                // The bundled Windows backend forwards the native UTF-16 cursor offset.
                edit.utf16_offsets = true;
#endif
                return edit;
            }
            break;
    }
    return std::nullopt;
}

}  // namespace Corona::Systems::UI
