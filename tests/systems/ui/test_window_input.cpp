#include <host/ui/sdl/sdl_utils.h>
#include <host/ui/window_input.h>

#include <stdexcept>
#include <string>

namespace {
using namespace Corona;
using namespace Corona::Systems::UI;

void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

void keyboard() {
    SDL_Event event{};
    event.type = SDL_EVENT_KEY_DOWN;
    event.key.windowID = 17;
    event.key.key = SDLK_LEFT;
    event.key.mod = SDL_KMOD_CTRL | SDL_KMOD_SHIFT;
    event.key.repeat = true;
    check(event_window_id(event) == 17 && !translate_sdl_input(event, 18), "key crossed windows");
    auto key = std::get<WindowInput::Key>(translate_sdl_input(event, 17).value());
    check(key.pressed && key.repeat && key.virtual_key == 0x25, "repeated left arrow");
    check(key.modifiers.control && key.modifiers.shift && !key.modifiers.alt, "wrong modifiers");
#ifdef _WIN32
    check((key.native_code & (1 << 24)) && (key.native_code & (1 << 30)), "extended repeat bits");
#endif
    event.type = SDL_EVENT_KEY_UP;
    key = std::get<WindowInput::Key>(translate_sdl_input(event, 17).value());
    check(!key.pressed && !key.repeat, "release remained pressed");
#ifdef _WIN32
    check(key.native_code < 0, "missing key release flag");
#endif
    auto mods = translate_modifiers(SDL_KMOD_ALT | SDL_KMOD_NUM, SDL_BUTTON_LMASK | SDL_BUTTON_MMASK);
    check(mods.alt && mods.num_lock && mods.left && mods.middle && !mods.right && !mods.control, "mouse flags");
}

void owned_text_and_composition() {
    SDL_Event event{};
    std::string utf8 = "中文";
    event.type = SDL_EVENT_TEXT_INPUT;
    event.text.windowID = 12;
    event.text.text = utf8.c_str();
    check(event_window_id(event) == 12 && !translate_sdl_input(event, 13), "text crossed windows");
    auto text = translate_sdl_input(event, 12).value();
    utf8.clear();
    check(std::get<WindowInput::Text>(text).utf8 == "中文", "text payload not copied");
    event.text.text = nullptr;
    check(!translate_sdl_input(event, 12), "null text committed");

    event.type = SDL_EVENT_TEXT_EDITING;
    event.edit.windowID = 17;
    event.edit.text = "拼音";
    event.edit.start = 1;
    event.edit.length = 1;
    check(event_window_id(event) == 17 && !translate_sdl_input(event, 12), "IME crossed windows");
    auto edit = std::get<WindowInput::Composition>(translate_sdl_input(event, 17).value());
    check(edit.utf8 == "拼音" && edit.start == 1 && edit.length == 1, "IME selection");
#ifdef _WIN32
    check(edit.utf16_offsets, "Windows native IME uses UTF-16 offsets");
#else
    check(!edit.utf16_offsets, "expected Unicode scalar offsets");
#endif
    event.edit.text = nullptr;
    check(std::get<WindowInput::Composition>(translate_sdl_input(event, 17).value()).utf8.empty(),
          "IME cancellation was dropped");
}
}  // namespace

int main() {
    keyboard();
    owned_text_and_composition();
}
