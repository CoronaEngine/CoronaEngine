#include <services/host_services/input_queue.h>

#include <atomic>
#include <mutex>
#include <utility>
#include <vector>

// Shared input queue: the UI module writes events and the Python host drains them.
// It carries no CEF or JSON types.
namespace Corona::Host {
namespace {

struct QueuedInput {
    InputEvent event;
    std::function<bool()> current;
};

std::mutex input_mutex;
std::vector<QueuedInput> input_queue;
std::atomic<int> game_mode{0};
std::atomic<bool> text_requested{false};

}  // namespace

void enqueue_input_event(InputEvent event, std::function<bool()> current) {
    std::lock_guard lock(input_mutex);
    // Only contiguous, unguarded main-window motion can share a sample.
    // Clicks, wheel events and Web callbacks must retain their ordering.
    if (!current && event.kind == "mouse" && event.event == "move" && !input_queue.empty()) {
        auto& last = input_queue.back();
        if (!last.current && last.event.kind == "mouse" && last.event.event == "move") {
            last.event.dx += event.dx;
            last.event.dy += event.dy;
            last.event.x = event.x;
            last.event.y = event.y;
            return;
        }
    }
    input_queue.push_back({std::move(event), std::move(current)});
}

std::vector<InputEvent> drain_input_events() {
    std::vector<QueuedInput> pending;
    {
        std::lock_guard lock(input_mutex);
        pending.swap(input_queue);
    }
    std::vector<InputEvent> events;
    events.reserve(pending.size());
    for (auto& item : pending) {
        if (!item.current || item.current()) {
            events.push_back(std::move(item.event));
        }
    }
    return events;
}

void set_game_input_mode(int mode) {
    game_mode.store(mode);
}

int game_input_mode() {
    return game_mode.load();
}

void set_game_text_input(bool enabled) {
    text_requested.store(enabled);
}

bool game_text_input() {
    return text_requested.load();
}

}  // namespace Corona::Host
