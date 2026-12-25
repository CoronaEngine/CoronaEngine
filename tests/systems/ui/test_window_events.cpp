#include <host/ui/window_system.h>
#include <host/ui/sdl/sdl_window_manager.h>
#include <services/host_services/input_queue.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <string_view>
#include <stdexcept>
#include <vector>

namespace {
using namespace Corona;

void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

struct Listener final : WindowObserver {
    Listener() { subscribe_windows(); }
    std::vector<WindowInfo> opened;
    std::vector<WindowKey> closed;
    std::vector<std::pair<WindowKey, WindowInput::Input>> inputs;
    WindowKey delay{};
    std::optional<WindowTicket> delayed;
    unsigned pumps{};
    bool reject_press{};

    void window_opened(const WindowInfo& window) override { opened.push_back(window); }
    bool window_input(WindowKey key, const WindowInput::Input& value) override {
        inputs.emplace_back(key, value);
        const auto* click = std::get_if<WindowInput::MouseClick>(&value);
        return !(reject_press && click && !click->released);
    }
    void window_closing(WindowKey key, WindowClose& request) override {
        closed.push_back(key);
        if (delay == key) delayed = request.participate();
    }
    void pump_windows(std::vector<WindowFeedback>&) override { ++pumps; }
};

void post(SDL_Event event) {
    check(SDL_PushEvent(&event), "input enqueue failed");
}

void exercise() {
    using namespace std::chrono_literals;
    Listener first, second;
    Systems::WindowSystem system;
    auto& windows = Systems::UI::SdlWindowManager::instance();
    check(system.initialize(nullptr), "window-only initialization failed");
    system.start();
    const auto main = windows.find_by_surface(windows.main_surface())->key();
    const auto other = system.create_window("Secondary input", 320, 240);
    check(main && other && main != other, "independent windows were not created");
    check(first.opened.size() == 2 && second.opened.size() == 2 && first.opened.front().primary &&
          !first.opened.back().primary && first.opened.back().key == other, "missing creation");
    auto* item = windows.find(other);
    check(item && windows.adopt_platform_window(item->window) && first.opened.size() == 2,
          "adoption must be idempotent");
    system.update();
    first.inputs.clear();

    SDL_Event focus{};
    focus.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
    focus.window.windowID = other.id;
    post(focus);
    SDL_Event input{};
    input.type = SDL_EVENT_TEXT_EDITING;
    input.edit.windowID = other.id;
    input.edit.text = "\xe4\xb8\xad\xe6\x96\x87";
    input.edit.start = 1;
    input.edit.length = 1;
    post(input);
    input = {};
    input.type = SDL_EVENT_TEXT_INPUT;
    input.text.windowID = main.id;
    input.text.text = "wrong-window";
    post(input);
    input.text.windowID = other.id;
    input.text.text = "x";
    for (int i = 0; i < 600; ++i) post(input);
    for (int i = 0; i < 5; ++i) system.update();
    unsigned count = 0, ime = 0;
    for (const auto& [key, value] : first.inputs) {
        if (const auto* text = std::get_if<WindowInput::Text>(&value)) {
            check(key == other && text->utf8 == "x", "text crossed windows");
            ++count;
        }
        if (const auto* comp = std::get_if<WindowInput::Composition>(&value)) {
            check(key == other && comp->start == 1 && comp->length == 1 &&
                  comp->utf8 == "\xe4\xb8\xad\xe6\x96\x87", "IME preedit changed");
            ++ime;
        }
    }
    check(count == 600 && ime == 1 && first.pumps >= 6, "input batch lost events or starved the pump");

    SDL_Event click{};
    click.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    click.button.windowID = other.id;
    click.button.button = SDL_BUTTON_LEFT;
    click.button.x = click.button.y = 15;
    post(click);
    focus.type = SDL_EVENT_WINDOW_FOCUS_LOST;
    post(focus);
    system.update();
    check(std::any_of(first.inputs.begin(), first.inputs.end(), [&](const auto& pair) {
        return pair.first == other && std::holds_alternative<WindowInput::CaptureLost>(pair.second);
    }), "focus loss did not cancel capture");

    // Even in editor Play a drag originating on the secondary window owns
    // its release, including when SDL reports it in primary coordinates.
    Host::set_game_input_mode(2);
    (void)Host::drain_input_events();
    first.inputs.clear();
    post(click);
    auto up = click;
    up.type = SDL_EVENT_MOUSE_BUTTON_UP;
    up.button.windowID = main.id;
    up.button.x = 47;
    post(up);
    system.update();
    check(std::any_of(first.inputs.begin(), first.inputs.end(), [&](const auto& pair) {
        const auto* value = std::get_if<WindowInput::MouseClick>(&pair.second);
        return pair.first == other && value && value->released;
    }), "captured release crossed windows");
    for (const auto& event : Host::drain_input_events())
        check(event.kind != "mouse" || event.event != "up", "secondary drag entered the gameplay queue");
    Host::set_game_input_mode(0);

    // Replacing an input client between batches must not pass held buttons
    // or in-progress composition to its successor. Also cover queue rejection.
    for (bool reject : {false, true}) {
        first.inputs.clear();
        second.reject_press = reject;
        post(click);
        system.update();
        if (!reject) WindowEvents::instance().reset_input(other);
        up.button.windowID = other.id;
        post(up);
        post(input);
        system.update();
        unsigned cancelled = 0;
        for (const auto& [key, value] : first.inputs) {
            if (key != other) continue;
            if (std::holds_alternative<WindowInput::CaptureLost>(value)) ++cancelled;
            const auto* button = std::get_if<WindowInput::MouseClick>(&value);
            check(!button || !button->released, "stale mouse release reached a new client");
            check(!std::holds_alternative<WindowInput::Text>(value), "stale focus delivered text");
        }
        check(cancelled == 1, "input reset missed or repeated capture cancellation");
    }
    second.reject_press = false;
    first.delay = second.delay = other;
    check(system.close_window(other), "secondary close refused");
    check(first.delayed && second.delayed && first.closed.size() == 1, "missing close participants");
    check(!windows.request_remove_secondary_window(item->surface, 3ms) && windows.find(other),
          "timed-out request destroyed the native window");
    first.delayed->succeed();
    check(system.close_window(other), "close retry failed");
    system.update();
    check(windows.find(other) && first.closed.size() == 1, "retry replaced the original request");
    second.delayed->succeed();
    system.update();
    check(!windows.find(other) && !system.close_window(other) && windows.find(main) && system.is_running(),
          "secondary lifetime leaked into the primary");
    check(system.close_window(main) && !system.is_running(), "primary did not stop the host");
    system.stop();
    system.shutdown();
    check(!windows.main_surface() && first.closed.size() == 2, "window-only teardown failed");
}
}  // namespace

int main() {
    const auto* enabled = std::getenv("CORONA_RUN_GPU_SMOKE");
    if (!enabled || std::string_view(enabled) != "1") return 77;
    try { exercise(); }
    catch (const std::exception& e) { SDL_Log("%s", e.what()); return 1; }
}
