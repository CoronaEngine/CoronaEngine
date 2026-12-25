#include <host/html/html_host.h>
#include <host/html/html_panel_content.h>
#include <host/html/html_service.h>
#include <host/ui/input_router.h>

#include <SDL3/SDL.h>

#include <chrono>
#include <iostream>
#include <stdexcept>

namespace {
using namespace Corona::Panels;
using namespace std::chrono_literals;
using Corona::Systems::UI::InputRouter;

// Two panels in one synthetic SDL window, with different content origins.
constexpr SDL_WindowID window = 72;
constexpr SDL_FRect left{12, 24, 160, 80};
constexpr SDL_FRect right{180, 40, 160, 81};

enum class Color { Red, Blue, Green };

void wait_for_color(PanelContent& content, Corona::CpuFrameReader& reader, Color color) {
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    do {
        for (const auto& event : content.poll_events()) {
            if (event.kind == Event::Kind::Failed || event.kind == Event::Kind::Closed)
                throw std::runtime_error("page failed or closed before input completed");
        }
        if (auto frame = reader.take_latest()) {
            if (frame->view != reader.view() || frame->width != 160 || (frame->height != 80 && frame->height != 81) ||
                !frame->valid())
                throw std::runtime_error("unexpected CPU frame");
            // Sample the background below the text box, away from the caret.
            const auto* pixel = frame->bgra.data() + 4 * (60 * frame->width + 140);
            if (pixel[0] == (color == Color::Blue ? 255 : 0) &&
                pixel[1] == (color == Color::Green ? 255 : 0) &&
                pixel[2] == (color == Color::Red ? 255 : 0) && pixel[3] == 255) return;
        }
        const auto delay = content.prepare_wait(16ms, [] {
            SDL_Event signal{};
            signal.type = SDL_EVENT_USER;
            SDL_PushEvent(&signal);
        });
        if (delay.count() > 0) SDL_WaitEventTimeout(nullptr, static_cast<int>(delay.count()));
        // Finish the SDL poll cycle exactly as the native loop does.
        // A timed wait can leave a poll sentinel ahead of the next click.
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            if (event.type != SDL_EVENT_USER)
                throw std::runtime_error("unexpected input during browser wait");
        }
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error(color == Color::Green
        ? "page did not receive the wheel, click, key, text and IME events"
        : "missing initial frame or incorrect panel route");
}

void click_and_type(InputRouter& router, SDL_FRect content, ViewId target, bool clear_before_commit) {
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
            e.button.x = content.x + 20;
            e.button.y = content.y + 20;
        } else if (type == SDL_EVENT_MOUSE_WHEEL) {
            e.wheel.windowID = window;
            e.wheel.mouse_x = content.x + 20;
            e.wheel.mouse_y = content.y + 20;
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
    SDL_Event event{};
    while (SDL_PollEvent(&event)) router.route(event);
    if (router.focused() != target) throw std::runtime_error("focus did not follow the SDL click");
}

void exercise(PanelContent& content) {
    const auto a = content.open({160, 80, 0});
    const auto b = content.open({160, 81, 0});
    if (!a || !b) throw std::runtime_error("view creation rejected");
    auto first = content.acquire_frame_reader(a);
    auto second = content.acquire_frame_reader(b);
    if (!first || !second) throw std::runtime_error("frame reader binding failed");
    wait_for_color(content, first, Color::Red);
    wait_for_color(content, second, Color::Blue);

    InputRouter router(&content);
    router.set_layout({{a, window, left}, {b, window, right}});
    router.focus(a);
    click_and_type(router, right, b, true);
    wait_for_color(content, second, Color::Green);
    click_and_type(router, left, a, false);
    wait_for_color(content, first, Color::Green);
    router.reset();
    content.close(b);
    content.close(a);
    std::cout << "SDL click, wheel, key, text and IME commit reached both single-process HTML views\n";
}
}  // namespace

int main(int argc, char* argv[]) {
    using namespace Corona::Html;
    if (auto code = initialize_for_process(argc, argv)) return *code;
    auto service = create_html_service();
    if (!service->start()) return 1;
    int result = 0;
    try {
        if (!SDL_Init(SDL_INIT_EVENTS)) throw std::runtime_error(SDL_GetError());
        auto panels = create_panel_content(service, PANEL_INPUT_PAGE);
        if (!panels) throw std::runtime_error("panel content unavailable");
        exercise(*panels);
    } catch (const std::exception& error) {
        std::cerr << "HtmlSdlInputTests: " << error.what() << '\n';
        result = 1;
    }
    service->shutdown();
    SDL_Quit();
    return result;
}
