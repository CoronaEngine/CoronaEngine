#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <functional>
#include <string>
#include <vector>

namespace Corona::Host {

// Owned SDL/Web input consumed by the Python runtime. No CEF or JSON types.
//
// Named fields, not positional slots. The Web reader already speaks these names
// (`code`/`key`/`modifiers` for a key, `event`/`button`/`x`/`y` for the mouse), so the
// struct keeps the spelling instead of flattening it into `arg0..arg4`: a Python consumer
// reading `event.code` cannot silently read the wrong slot, and a reviewer reading the
// binding cannot mistake one for another.
//
// `kind` is the wire spelling the Web request uses as `type` - "keyDown", "keyUp" or
// "mouse" - so the value Python sees is the value JavaScript sent.
//
// The three identity fields are stamped from the accepted Web request. They are empty for
// SDL input, which has no Web context and therefore no archive, scene or camera to name.
struct InputEvent {
    std::string kind;  // "keyDown" | "keyUp" | "text" | "mouse" | "pointerState" | "reset" (game focus lost)

    // Identity of the accepted Web request; empty for SDL input.
    std::string archive_session, scene_id, camera_id;

    // Keyboard payload; empty for mouse events.
    std::string code, key, modifiers;
    unsigned scancode_id = 0;
    std::string scancode, text;

    // Mouse payload; empty for keyboard events.
    std::string event, button;
    double x = 0, y = 0;
    // Relative motion for game input; zero for Web events.
    double dx = 0, dy = 0;

    std::uint64_t timestamp_ns = 0;
    // Modifier bits, low to high: Ctrl, Shift, Alt, Meta, Caps, Num, Scroll.
    unsigned window_id = 0, device_id = 0, modifier_mask = 0, clicks = 0;
    bool repeat = false;
    std::string source = "web";
    double scale_x = 1, scale_y = 1;
    double viewport_x = 0, viewport_y = 0, viewport_width = 0, viewport_height = 0;
};

// A Web event remains valid only while its native context and archive are alive.
// SDL input has no Web context and uses the same queue without a guard.
struct InputStats {
    static constexpr std::uint64_t capacity = 4096;
    std::uint64_t events_received{}, events_processed{}, events_merged{}, events_dropped{};
    std::uint64_t queue_size{}, queue_peak{}, overflow_resets{};
    double latency_ms{};  // Oldest delivered sample in the last non-empty drain.
};
// Null selects the script queue. Plugin readers join on their first drain.
InputStats input_stats(const void* reader = nullptr);
void remove_input_reader(const void* reader);

void enqueue_input_event(InputEvent event, std::function<bool()> current = {});
std::vector<InputEvent> drain_input_events(const void* reader = nullptr);

// Game input ownership. 0 = gameplay: SDL events go into this queue and the Web page
// receives none. 1 = ui: SDL events still go to the Web page (menus, text fields) and
// the queue stays empty. 2 = editor Play: SDL events go to both the queue and the Web
// page, so the editor can still receive Stop / Shift+F5 while the game runs.
void set_game_input_mode(int mode);
int game_input_mode();

// The SDL thread applies the request to the primary window on its next pump.
struct GameMouse {
    bool relative = false, visible = true, confined = false;
    std::string cursor = "default";
    std::vector<unsigned char> rgba;
    unsigned width = 0, height = 0, hot_x = 0, hot_y = 0;
};

void set_game_mouse(GameMouse settings);
std::shared_ptr<const GameMouse> game_mouse();
void warp_game_mouse(double x, double y);
std::optional<std::pair<double, double>> take_mouse_warp();

void set_game_text_input(bool enabled);
bool game_text_input();

} // namespace Corona::Host
