#include <host/panels/panel_input.h>
#include <host/ui/input_router.h>

#include <algorithm>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace Corona::Panels;
using Corona::Systems::UI::InputRouter;

constexpr ViewId back{1, 1}, front{2, 2}, detached{3, 3};
constexpr SDL_WindowID primary = 7, secondary = 12;

void check(bool ok, const char* message) {
    if (!ok) {
        std::cerr << "InputRouterTests: " << message << '\n';
        std::exit(1);
    }
}

struct Recorder final : InputSink {
    struct Post { ViewId id; Input input; };
    std::deque<Post> posts;
    bool reject_next = false;

    bool post_input(ViewId id, Input input) override {
        if (std::exchange(reject_next, false)) return false;
        posts.push_back({id, std::move(input)});
        return true;
    }

    // Ignore hover updates when checking the order of discrete events.
    template <typename T>
    T next(ViewId expected) {
        while (!posts.empty() && std::holds_alternative<MouseMove>(posts.front().input))
            posts.pop_front();
        check(!posts.empty() && posts.front().id == expected &&
                  std::holds_alternative<T>(posts.front().input), "incorrect event order or target");
        auto value = std::get<T>(std::move(posts.front().input));
        posts.pop_front();
        return value;
    }

    bool moved(ViewId expected, bool leave) const {
        return std::any_of(posts.begin(), posts.end(), [&](const Post& p) {
            const auto* move = std::get_if<MouseMove>(&p.input);
            return p.id == expected && move && move->leave == leave;
        });
    }
};

SDL_Event button(SDL_WindowID window, float x, float y, bool down, Uint8 which = SDL_BUTTON_LEFT) {
    SDL_Event event{};
    event.button.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    event.button.windowID = window;
    event.button.button = which;
    event.button.down = down;
    event.button.clicks = 1;
    event.button.x = x;
    event.button.y = y;
    return event;
}

SDL_Event motion(SDL_WindowID window, float x, float y) {
    SDL_Event event{};
    event.motion.type = SDL_EVENT_MOUSE_MOTION;
    event.motion.windowID = window;
    event.motion.x = x;
    event.motion.y = y;
    return event;
}

SDL_Event blur(SDL_WindowID window) {
    SDL_Event event{};
    event.window.type = SDL_EVENT_WINDOW_FOCUS_LOST;
    event.window.windowID = window;
    return event;
}

void test_focus_order_and_text() {
    Recorder log;
    InputRouter router(&log);
    router.set_layout({{front, primary, {40, 10, 80, 90}}, {back, primary, {0, 0, 180, 100}}});
    router.focus(back);
    log.posts.clear();

    // These records arrive in one poll loop before the next native layout.
    router.route(button(primary, 47, 22, true));
    router.route(button(primary, 47, 22, false));
    SDL_Event key{};
    key.key.type = SDL_EVENT_KEY_DOWN;
    key.key.windowID = primary;
    key.key.key = SDLK_A;
    key.key.mod = SDL_KMOD_SHIFT;
    key.key.down = true;
    router.route(key);
    key.key.repeat = true;
    router.route(key);
    key.key.type = SDL_EVENT_KEY_UP;
    key.key.down = false;
    router.route(key);
    char preedit[] = "zhong", commit[] = "中";
    SDL_Event text{};
    text.edit.type = SDL_EVENT_TEXT_EDITING;
    text.edit.windowID = primary;
    text.edit.text = preedit;
    text.edit.start = 1;
    text.edit.length = 2;
    router.route(text);
    preedit[0] = 'x';
    text.text.type = SDL_EVENT_TEXT_INPUT;
    text.text.windowID = primary;
    text.text.text = commit;
    router.route(text);
    commit[0] = '\0';

    check(!log.next<Focus>(back).focused && log.next<Focus>(front).focused, "focus did not transfer");
    const auto down = log.next<MouseClick>(front);
    check(!down.released && down.mouse.x == 7 && down.mouse.y == 12, "wrong local click coordinates");
    check(log.next<MouseClick>(front).released, "lost button release");
    const auto press = log.next<Key>(front);
    const auto repeat = log.next<Key>(front);
    const auto release = log.next<Key>(front);
    check(press.pressed && press.virtual_key == 'A' && press.modifiers.shift && !press.repeat &&
              repeat.pressed && repeat.repeat && !release.pressed && !release.repeat,
          "key state or modifiers did not survive routing");
    const auto edit = log.next<Composition>(front);
    check(edit.utf8 == "zhong" && edit.start == 1 && edit.length == 2, "invalid preedit payload");
    check(log.next<Text>(front).utf8 == "中", "commit must own the original UTF-8 text");
    key.key.windowID = secondary;
    text.text.windowID = secondary;
    text.text.text = "foreign";
    router.route(key);
    router.route(text);
    router.route(blur(secondary));
    check(router.focused() == front && log.posts.empty(), "unrelated window affected focus or input");
}

void test_capture_and_release() {
    Recorder log;
    InputRouter router(&log);
    router.set_layout({{front, primary, {20, 10, 80, 90}, {120, 40}},
                       {detached, secondary, {0, 0, 100, 100}, {-300, -50}}});
    router.route(button(primary, 24, 15, true));
    router.route(button(primary, 24, 15, true, SDL_BUTTON_RIGHT));
    check(router.has_capture(), "missing capture on press");
    log.posts.clear();
    router.route(button(secondary, 10, 8, false));
    check(router.has_capture(), "first release cancelled capture");
    const auto first = log.next<MouseClick>(front);
    check(first.released && first.button == MouseButton::Left &&
              first.mouse.x == -430 && first.mouse.y == -92, "cross-window capture coordinates changed");
    auto drag = motion(secondary, 12, 10);
    drag.motion.state = SDL_BUTTON_RMASK;
    router.route(drag);
    check(log.moved(front, false) && !log.moved(detached, false), "capture released before the last button");
    router.route(button(secondary, 12, 10, false, SDL_BUTTON_RIGHT));
    check(!router.has_capture(), "last release did not end capture");
    const auto last = log.next<MouseClick>(front);
    check(last.released && last.button == MouseButton::Right, "right release missed its capture owner");
    router.route(motion(secondary, 16, 10));
    check(log.moved(detached, false), "capture persisted after final button release");
    log.posts.clear();
    router.route(motion(secondary, 105, 10));
    check(log.moved(detached, true), "leaving a view must send a leave notification");
}

void test_occlusion_wheel_and_retirement() {
    Recorder log;
    InputRouter router(&log);
    router.set_layout({{{}, primary, {0, 0, 100, 20}}, {front, primary, {0, 0, 100, 90}}});
    router.route(button(primary, 5, 5, true));
    auto drag = motion(primary, 15, 50);
    drag.motion.state = SDL_BUTTON_LMASK;
    router.route(drag);
    router.route(button(primary, 15, 50, false));
    check(!router.focused() && log.posts.empty(), "native chrome leaked a click to the underlying view");

    SDL_Event wheel{};
    wheel.wheel.type = SDL_EVENT_MOUSE_WHEEL;
    wheel.wheel.windowID = primary;
    wheel.wheel.mouse_x = 15;
    wheel.wheel.mouse_y = 50;
    wheel.wheel.x = 0.5f;
    wheel.wheel.y = -2;
    wheel.wheel.direction = SDL_MOUSEWHEEL_FLIPPED;
    router.route(wheel);
    const auto scroll = log.next<MouseWheel>(front);
    check(scroll.dx == -60 && scroll.dy == 240, "flipped fractional wheel deltas changed");

    router.route(button(primary, 15, 50, true));
    log.posts.clear();
    router.route(blur(primary));
    check(!router.focused() && std::any_of(log.posts.begin(), log.posts.end(), [](const Recorder::Post& p) {
        return p.id == front && std::holds_alternative<CaptureLost>(p.input);
    }), "focus loss did not cancel capture");
    router.route(button(primary, 15, 50, true));
    constexpr ViewId reopened{front.slot, front.generation + 1};
    router.set_layout({{reopened, primary, {0, 0, 100, 90}}});
    check(!router.focused(), "a replacement view inherited focus from a retired generation");
    log.posts.clear();
    router.route(motion(primary, 22, 40));
    check(log.moved(reopened, false) && !log.moved(front, false), "retired view retained capture");
    router.set_enabled(false);
    log.posts.clear();
    router.route(button(primary, 15, 50, true));
    router.route(wheel);
    check(!router.focused() && log.posts.empty(), "disabled panel routing accepted input");
    router.reset();
}

void test_window_state_and_rejected_input() {
    Recorder log;
    InputRouter router(&log);
    router.set_layout({{front, primary, {0, 0, 100, 90}}, {back, primary, {100, 0, 100, 90}},
                       {detached, secondary, {0, 0, 100, 90}}});
    check(router.hit_test(primary, {100, 0}) == back && !router.hit_test(primary, {200, 0}),
          "adjacent regions need half-open boundaries");
    SDL_Event key{};
    key.key.type = SDL_EVENT_KEY_DOWN;
    key.key.windowID = primary;
    key.key.mod = SDL_KMOD_CTRL;
    router.route(key);
    key.key.windowID = secondary;
    key.key.mod = SDL_KMOD_SHIFT;
    router.route(key);
    router.route(button(primary, 15, 50, true));
    check(log.next<Focus>(front).focused, "missing click focus");
    const auto mods = log.next<MouseClick>(front).mouse.modifiers;
    check(mods.control && !mods.shift && mods.left, "another window changed the click modifiers");

    SDL_Event moved{};
    moved.window.type = SDL_EVENT_WINDOW_MOVED;
    moved.window.windowID = secondary;
    moved.window.data1 = -500;
    moved.window.data2 = 100;
    router.route(moved);
    router.route(motion(secondary, 20, 30));
    const auto mouse = std::get<MouseMove>(log.posts.back().input).mouse;
    check(mouse.x == -480 && mouse.y == 130 && mouse.modifiers.control,
          "captured motion ignored the new window origin or keyboard owner");
    log.posts.clear();
    log.reject_next = true;
    router.route(motion(primary, 20, 50));
    check(!router.has_capture() && !router.focused(), "rejected drag retained capture or focus");
    log.next<CaptureLost>(front);
    check(!log.next<Focus>(front).focused, "rejected drag did not request focus reset");
    router.route(button(primary, 20, 50, false));
    check(log.posts.empty(), "release leaked after recovery");

    SDL_Event closed{};
    closed.window.type = SDL_EVENT_WINDOW_DESTROYED;
    closed.window.windowID = secondary;
    router.route(closed);
    router.route(button(secondary, 20, 50, true));
    check(log.posts.empty(), "destroyed window still owns input");

    InputRouter native_only(nullptr);
    native_only.set_layout({{front, primary, {0, 0, 100, 90}}});
    native_only.route(button(primary, 15, 50, true));
    check(!native_only.focused() && !native_only.has_capture(), "native-only host acquired panel input");
}
}  // namespace

int main() {
    test_focus_order_and_text();
    test_capture_and_release();
    test_occlusion_wheel_and_retirement();
    test_window_state_and_rejected_input();
    std::cout << "InputRouterTests passed\n";
}
