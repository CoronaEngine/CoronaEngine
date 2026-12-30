#include <host/ui/sdl/sdl_utils.h>
#include <host/ui/sdl/sdl_window_manager.h>
#include <host/ui/window_input.h>
#include <services/host_services/input_queue.h>

#include <cstdio>
#include <stdexcept>
#include <string>

namespace {
using namespace Corona;
using namespace Corona::Systems::UI;

void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

void game_input() {
    Host::set_game_input_mode(2);
    WindowInputRouter router;
    router.begin_batch(nullptr);
    ManagedWindow window;
    window.window_id = 17;
    window.generation = 1;
    window.is_main = true;
    window.geometry = {100, 100, 100, 100, 0, 0, true};
    SDL_Event key{};
    key.type = SDL_EVENT_KEY_DOWN;
    key.key.windowID = 17;
    for (const auto code : {SDLK_F3, SDLK_F24, SDLK_KP_7, SDLK_HOME, SDLK_SEMICOLON}) {
        key.key.key = code;
        router.route(window, key);
    }
    key.key.repeat = true;
    key.key.mod = SDL_KMOD_CTRL | SDL_KMOD_NUM;
    key.key.which = 8;
    key.key.timestamp = 123;
    router.route(window, key);
    key.key.repeat = false;
    key.key.key = SDLK_Z;
    key.key.scancode = SDL_SCANCODE_W;
    router.route(window, key);
    SDL_Event commit{};
    commit.type = SDL_EVENT_TEXT_INPUT;
    commit.text.windowID = 17;
    char text[] = "你好";
    commit.text.text = text;
    router.route(window, commit);  // Off by default.
    Host::set_game_text_input(true);
    SDL_Event preedit{};
    preedit.type = SDL_EVENT_TEXT_EDITING;
    preedit.edit.windowID = 17;
    preedit.edit.text = "nihao";
    router.route(window, preedit);
    router.route(window, commit);
    text[0] = 0;  // SDL's buffer does not outlive the pump.
    Host::set_game_text_input(false);
    SDL_Event wheel{};
    wheel.type = SDL_EVENT_MOUSE_WHEEL;
    wheel.wheel.windowID = 17;
    wheel.wheel.direction = SDL_MOUSEWHEEL_FLIPPED;
    wheel.wheel.y = 0.5f;
    router.route(window, wheel);
    SDL_Event click{};
    click.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    click.button.windowID = 17;
    click.button.button = SDL_BUTTON_X1;
    click.button.clicks = 2;
    click.button.which = 3;
    router.route(window, click);
    SDL_Event resize{};
    resize.type = SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED;
    resize.window.windowID = 17;
    window.geometry.pixel_width = 200;
    router.route(window, resize);
    SDL_Event lost{};
    lost.type = SDL_EVENT_WINDOW_FOCUS_LOST;
    lost.window.windowID = 17;
    router.route(window, lost);
    router.route(window, key); // Late key after loss of focus.
    auto events = Host::drain_input_events();
    check(events.size() == 12 && events[5].repeat, "missing raw repeat");
    events.erase(events.begin() + 5);
    check(events[5].device_id == 8 && events[5].timestamp_ns == 123 &&
          events[5].window_id == 17 && events[5].source == "sdl", "key metadata");
    check(events[7].modifier_mask == events[5].modifier_mask && events[7].modifier_mask != 0 &&
          events[7].viewport_width == 100, "pointer snapshot");
    Host::set_game_input_mode(0);
    check(events[0].code == "F3" && events[1].code == "F24" && events[2].code == "Numpad7" &&
          events[3].code == "Home" && events[4].code == "Semicolon", "game key codes");
    check(events[5].code == "KeyZ" && events[5].scancode == "W" &&
          events[5].scancode_id == SDL_SCANCODE_W, "physical key changed with layout");
    check(events[6].kind == "text" && events[6].text == "你好", "committed text ownership");
    check(events[7].event == "wheel" && events[7].dy == -0.5, "fractional flipped wheel");
    check(events[8].clicks == 2 && events[8].device_id == 3 && events[8].button == "x1", "click data");
    check(events[9].kind == "pointerState" && events[9].scale_x == 2, "DPI change without motion");
    check(events[10].kind == "reset", "gameplay was not reset on focus loss");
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
    try {
        game_input();
        keyboard();
        owned_text_and_composition();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
