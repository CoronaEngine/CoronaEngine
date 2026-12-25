#include <host/html/html_host.h>
#include <host/html/html_service.h>
#include <host/html/html_system.h>
#include <host/ui/window_system.h>
#include <host/ui/sdl/sdl_window_manager.h>

#include <cstdlib>
#include <string_view>
#include <SDL3/SDL.h>

#include <chrono>
#include <iostream>
#include <stdexcept>

namespace {
using namespace Corona;
using namespace Corona::Html;
using namespace std::chrono_literals;
using Corona::Systems::WindowSystem;

enum class Color { Red, Blue, Green };

void wait_for_color(WindowSystem& windows, Corona::CpuFrameReader& reader, Color color) {
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    do {
        windows.update();
        if (!windows.is_running()) throw std::runtime_error("window closed before input completed");
        if (auto frame = reader.take_latest()) {
            if (frame->view != reader.view() || frame->width < 160 || frame->height < 80 ||
                !frame->valid())
                throw std::runtime_error("unexpected CPU frame");
            // Sample the background below the text box, away from the caret.
            const auto* pixel = frame->bgra.data() + 4 * (60 * frame->width + 140);
            if (pixel[0] == (color == Color::Blue ? 255 : 0) &&
                pixel[1] == (color == Color::Green ? 255 : 0) &&
                pixel[2] == (color == Color::Red ? 255 : 0) && pixel[3] == 255) return;
        }
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error(color == Color::Green
        ? "page did not receive the wheel, click, key, text and IME events"
        : "missing initial frame or incorrect window route");
}

void click_and_type(SDL_WindowID window, bool clear_before_commit) {
    // Queue everything before polling. Resolving keyboard focus later at draw
    // time would send the following keystrokes to the previous page.
    bool composing = false;
    for (const auto type : {SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP,
                            SDL_EVENT_KEY_DOWN, SDL_EVENT_TEXT_INPUT, SDL_EVENT_KEY_UP,
                            SDL_EVENT_TEXT_EDITING, SDL_EVENT_TEXT_INPUT, SDL_EVENT_MOUSE_WHEEL}) {
        SDL_Event e{};
        e.type = type;
        if (type == SDL_EVENT_MOUSE_BUTTON_DOWN || type == SDL_EVENT_MOUSE_BUTTON_UP) {
            e.button.windowID = window;
            e.button.button = SDL_BUTTON_LEFT;
            e.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            e.button.clicks = 1;
            e.button.x = 20;
            e.button.y = 20;
        } else if (type == SDL_EVENT_MOUSE_WHEEL) {
            e.wheel.windowID = window;
            e.wheel.mouse_x = 20;
            e.wheel.mouse_y = 20;
            e.wheel.y = -1;
        } else if (type == SDL_EVENT_KEY_DOWN || type == SDL_EVENT_KEY_UP) {
            e.key.windowID = window;
            e.key.down = type == SDL_EVENT_KEY_DOWN;
            e.key.key = SDLK_A;
            e.key.scancode = SDL_SCANCODE_A;
        } else if (type == SDL_EVENT_TEXT_EDITING) {
            composing = true;
            e.edit.windowID = window;
            e.edit.text = "zhong";
            e.edit.length = 5;
        } else {
            // SDL's Windows IME backend sends an empty preedit before the
            // committed text. Other backends may commit the composition directly.
            if (composing && clear_before_commit) {
                SDL_Event clear{};
                clear.edit.type = SDL_EVENT_TEXT_EDITING;
                clear.edit.windowID = window;
                clear.edit.text = "";
                if (!SDL_PushEvent(&clear)) throw std::runtime_error(SDL_GetError());
            }
            e.text.windowID = window;
            e.text.text = composing ? "中" : "a";
        }
        if (!SDL_PushEvent(&e)) throw std::runtime_error(SDL_GetError());
    }
}

void exercise(WindowSystem& windows, HtmlSystem& html, HtmlService& service) {
    auto& native = Systems::UI::SdlWindowManager::instance();
    const auto main = native.find_by_surface(native.main_surface())->key();
    const auto second_key = windows.create_window("Input", 320, 201);
    auto first = service.acquire_frame_reader(html.view_for(main));
    auto second = service.acquire_frame_reader(html.view_for(second_key));
    if (!first || !second) throw std::runtime_error("frame reader binding failed");
    wait_for_color(windows, first, Color::Red);
    wait_for_color(windows, second, Color::Blue);
    click_and_type(second_key.id, true);
    wait_for_color(windows, second, Color::Green);
    click_and_type(main.id, false);
    wait_for_color(windows, first, Color::Green);
    std::cout << "SDL click, wheel, key, text and IME commit reached both single-process HTML views\n";
}
}  // namespace

int main(int argc, char* argv[]) {
    const auto* enabled = std::getenv("CORONA_RUN_GPU_SMOKE");
    if (!enabled || std::string_view(enabled) != "1") return 77;
    if (auto code = initialize_for_process(argc, argv)) return *code;
    auto service = create_html_service();
    HtmlSystem html(service, WINDOW_INPUT_PAGE);
    WindowSystem windows;
    if (!html.initialize(nullptr) || !windows.initialize(nullptr)) return 1;
    html.start();
    windows.start();
    int result = 0;
    try {
        exercise(windows, html, *service);
    } catch (const std::exception& error) {
        std::cerr << "HtmlSdlInputTests: " << error.what() << '\n';
        result = 1;
    }
    windows.stop();
    html.stop();
    windows.shutdown();
    return result;
}
