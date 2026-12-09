#include <corona/systems/script/script_input.h>

#include <atomic>
#include <mutex>
#include <utility>
#include <vector>

// The input queue the Python runtime drains. It carries no CEF or JSON types, so it
// lives beside the Script system that owns the binding instead of inside the UI
// system's CEF transport: hosts without CEF still grant Python its input API.
namespace Corona::Systems::UI {
namespace {

struct QueuedInput {
    InputEvent event;
    std::function<bool()> current;
};

std::mutex input_mutex;
std::vector<QueuedInput> input_queue;
std::atomic<int> game_mode{0};

}  // namespace

void enqueue_input_event(InputEvent event, std::function<bool()> current) {
    std::lock_guard lock(input_mutex);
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

}  // namespace Corona::Systems::UI
