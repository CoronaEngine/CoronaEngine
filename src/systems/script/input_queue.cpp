#include <systems/script/script_input.h>

#include <kernel/core/runtime_context.h>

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

class InputEventQueue {
   public:
    void enqueue(InputEvent event, std::function<bool()> current) {
        std::lock_guard lock(mutex_);
        queue_.push_back({std::move(event), std::move(current)});
    }

    std::vector<InputEvent> drain() {
        std::vector<QueuedInput> pending;
        {
            std::lock_guard lock(mutex_);
            pending.swap(queue_);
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

    void set_game_mode(int mode) { game_mode_.store(mode); }
    int game_mode() const { return game_mode_.load(); }

   private:
    std::mutex mutex_;
    std::vector<QueuedInput> queue_;
    std::atomic<int> game_mode_{0};
};

InputEventQueue& input_event_queue() {
    if (auto* owned = RuntimeContext::find<InputEventQueue>()) return *owned;
    static InputEventQueue fallback;
    return fallback;
}

}  // namespace

void install_script_input_queue(Corona::RuntimeContext& context) {
    context.add<InputEventQueue>();
}

void enqueue_input_event(InputEvent event, std::function<bool()> current) {
    input_event_queue().enqueue(std::move(event), std::move(current));
}

std::vector<InputEvent> drain_input_events() {
    return input_event_queue().drain();
}

void set_game_input_mode(int mode) {
    input_event_queue().set_game_mode(mode);
}

int game_input_mode() {
    return input_event_queue().game_mode();
}

}  // namespace Corona::Systems::UI
