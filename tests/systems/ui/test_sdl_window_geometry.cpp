#include <host/ui/sdl/sdl_window_geometry.h>

#include <iostream>
#include <stdexcept>

using namespace Corona::Systems::UI;

namespace {
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Sink final : Corona::Panels::InputSink {
    bool lost_capture = false;
    bool lost_focus = false;
    bool post_input(Corona::Panels::ViewId, Corona::Panels::Input input) override {
        if (std::holds_alternative<Corona::Panels::CaptureLost>(input)) lost_capture = true;
        if (auto* focus = std::get_if<Corona::Panels::Focus>(&input)) lost_focus = !focus->focused;
        return true;
    }
};
}

int main() try {
    const Corona::Panels::ViewId view{1, 1};
    SdlWindowGeometry geometry{42, {-1200, 50}, {-1800, 90}, {800, 600}, {1200, 1200}, true};
    const auto main = geometry.workspace_geometry();
    check(main.width == 800 && main.height == 600, "logical size");
    check(main.screen_x == -1800 && main.screen_y == 90, "native origin");
    check(main.scale_x == 1.5f && main.scale_y == 2.f, "independent axes");
    const auto detached = geometry.content_geometry({20, 40, 100, 50});
    check(detached.screen_x == -1770 && detached.screen_y == 170, "panel placement");
    Sink sink;
    InputRouter input(&sink);
    input.set_workspace(geometry.workspace_region(view));
    check(input.hit_test(42, {0, 0}) == view && input.hit_test(42, {799, 599}) == view, "workspace hit");
    check(!input.hit_test(42, {800, 600}) && !input.hit_test(43, {0, 0}), "workspace bounds");
    input.set_layout({{{}, 42, {10, 10, 50, 40}}});
    check(!input.hit_test(42, {20, 20}), "overlay blocks workspace");
    input.set_layout({});
    check(input.hit_test(42, {20, 20}) == view, "workspace survives overlay removal");

    SDL_Event press{};
    press.button.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    press.button.windowID = 42;
    press.button.button = SDL_BUTTON_LEFT;
    press.button.x = 20;
    press.button.y = 20;
    input.route(press);
    check(input.has_capture() && input.focused() == view, "full-client focus and capture");
    geometry.logical = {1000, 900};
    geometry.pixels = {1500, 1350};
    input.set_workspace(geometry.workspace_region(view));
    input.set_layout({});
    check(input.has_capture() && input.focused() == view && input.hit_test(42, {990, 890}) == view,
          "logical resize should preserve focus and capture");
    input.set_workspace(geometry.workspace_region({1, 2}));
    check(!input.has_capture() && !input.focused() && sink.lost_focus && sink.lost_capture,
          "new view generation inherited a gesture");
    SDL_Event event{};
    event.window.type = SDL_EVENT_WINDOW_MOVED;
    event.window.windowID = 42;
    event.window.data1 = -50;
    event.window.data2 = 25;
    input.focus({1, 2});
    input.route(event);
    check(input.focused_region() && input.focused_region()->window_origin.x == -50,
          "move event did not update workspace origin");
    event.window.type = SDL_EVENT_WINDOW_MINIMIZED;
    input.route(event);
    check(!input.focused() && !input.hit_test(42, {20, 20}), "minimized client still active");

    geometry.visible = false;
    input.set_workspace(geometry.workspace_region(view));
    check(!input.hit_test(42, {0, 0}), "hidden workspace");
    geometry.visible = true;
    geometry.logical.x = 0;
    check(!geometry.drawable() && !geometry.workspace_region(view), "empty client");
    check(!read_window_geometry(nullptr).drawable(), "absent window");

    // A real hidden SDL client under the dummy driver needs no graphics context.
    SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
    check(SDL_Init(SDL_INIT_VIDEO), SDL_GetError());
    auto* window = SDL_CreateWindow("geometry", 320, 240, SDL_WINDOW_HIDDEN);
    check(window != nullptr, SDL_GetError());
    check(!read_window_geometry(window).drawable(), "hidden client exposed");
    check(SDL_ShowWindow(window), SDL_GetError());
    const auto shown = read_window_geometry(window);
    check(shown.drawable() && shown.logical.x == 320 && shown.logical.y == 240, "shown client missing");
    check(SDL_SetWindowSize(window, 480, 320), SDL_GetError());
    check(read_window_geometry(window).workspace_geometry().width == 480, "resize needs a render callback");
    SDL_DestroyWindow(window);
    SDL_Quit();
} catch (const std::exception& e) {
    std::cerr << "SdlWindowGeometryTests: " << e.what() << '\n';
    SDL_Quit();
    return 1;
}
