#include <services/host_services/input_queue.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <map>
#include <utility>
#include <vector>

// The UI publishes to the script queue and each subscribed plugin session.
// It carries no CEF or JSON types.
namespace Corona::Host {
namespace {

struct QueuedInput {
    InputEvent event;
    std::function<bool()> current;
    std::chrono::steady_clock::time_point queued = std::chrono::steady_clock::now();
};

std::mutex input_mutex;
std::shared_ptr<const GameMouse> mouse_settings = std::make_shared<GameMouse>();
std::optional<std::pair<double, double>> pending_warp;
struct Channel {
    std::vector<QueuedInput> events;
    InputStats stats;
};
Channel script;
std::map<const void*, Channel> readers;
std::atomic<int> game_mode{0};
std::atomic<bool> text_requested{false};

}  // namespace

InputStats input_stats(const void* reader) {
    std::lock_guard lock(input_mutex);
    const auto it = readers.find(reader);
    if (reader && it == readers.end()) return {};
    const auto& channel = reader ? it->second : script;
    auto result = channel.stats;
    result.queue_size = channel.events.size();
    return result;
}

static void append(Channel& channel, InputEvent event, std::function<bool()> current,
                   std::vector<std::vector<QueuedInput>>& discarded) {
    auto& input_queue = channel.events;
    auto& stats = channel.stats;
    ++stats.events_received;
    // Only contiguous, unguarded main-window motion can share a sample.
    // Clicks, wheel events and Web callbacks must retain their ordering.
    if (!current && event.kind == "mouse" && event.event == "move" && !input_queue.empty()) {
        auto& last = input_queue.back();
        if (!last.current && last.event.kind == "mouse" && last.event.event == "move" &&
            last.event.window_id == event.window_id && last.event.device_id == event.device_id &&
            last.event.source == event.source && last.event.modifier_mask == event.modifier_mask &&
            last.event.modifiers == event.modifiers) {
            event.dx += last.event.dx;
            event.dy += last.event.dy;
            last.event = std::move(event);
            ++stats.events_merged;
            return;
        }
    }
    // Leave the last quarter for transitions, committed text and reset events.
    if (input_queue.size() >= InputStats::capacity * 3 / 4 &&
        ((event.kind == "mouse" && event.event == "move") ||
         (event.kind == "keyDown" && event.repeat))) {
        ++stats.events_dropped;
        return;
    }
    if (input_queue.size() >= InputStats::capacity) {
        stats.events_dropped += input_queue.size();
        ++stats.overflow_resets;
        discarded.emplace_back().swap(input_queue);
        InputEvent reset;
        reset.kind = "reset";
        reset.source = "overflow";
        reset.timestamp_ns = event.timestamp_ns;
        input_queue.push_back({std::move(reset), {}});
    }
    input_queue.push_back({std::move(event), std::move(current)});
    stats.queue_peak = std::max<std::uint64_t>(stats.queue_peak, input_queue.size());
}

void enqueue_input_event(InputEvent event, std::function<bool()> current) {
    // Destroy stale guard captures only after unlocking.
    std::vector<std::vector<QueuedInput>> discarded;
    std::lock_guard lock(input_mutex);
    for (auto& [_, channel] : readers) append(channel, event, current, discarded);
    append(script, std::move(event), std::move(current), discarded);
}

void remove_input_reader(const void* reader) {
    decltype(readers)::node_type removed;
    std::lock_guard lock(input_mutex);
    removed = readers.extract(reader);
}

std::vector<InputEvent> drain_input_events(const void* reader) {
    std::vector<QueuedInput> pending;
    {
        std::lock_guard lock(input_mutex);
        // Preserve the legacy first drain without consuming script input.
        if (reader) {
            auto [it, inserted] = readers.try_emplace(reader);
            if (inserted) {
                pending = script.events;
                auto& stats = it->second.stats;
                stats.queue_peak = stats.events_received = pending.size();
            } else {
                pending.swap(it->second.events);
            }
        } else {
            pending.swap(script.events);
        }
    }
    if (pending.empty()) return {};
    const auto now = std::chrono::steady_clock::now();
    double latency = 0;
    std::vector<InputEvent> events;
    events.reserve(pending.size());
    for (auto& item : pending) {
        if (!item.current || item.current()) {
            if (events.empty()) latency = std::chrono::duration<double, std::milli>(now - item.queued).count();
            events.push_back(std::move(item.event));
        }
    }
    {
        std::lock_guard lock(input_mutex);
        auto& stats = reader ? readers.at(reader).stats : script.stats;
        stats.events_processed += events.size();
        stats.events_dropped += pending.size() - events.size();
        if (!events.empty()) stats.latency_ms = latency;
    }
    return events;
}

void set_game_mouse(GameMouse settings) {
    std::lock_guard lock(input_mutex);
    mouse_settings = std::make_shared<GameMouse>(std::move(settings));
    if (mouse_settings->relative) pending_warp.reset();
}

std::shared_ptr<const GameMouse> game_mouse() {
    std::lock_guard lock(input_mutex);
    return mouse_settings;
}

void warp_game_mouse(double x, double y) {
    std::lock_guard lock(input_mutex);
    pending_warp.emplace(x, y);
}

std::optional<std::pair<double, double>> take_mouse_warp() {
    std::lock_guard lock(input_mutex);
    return std::exchange(pending_warp, std::nullopt);
}

void set_game_input_mode(int mode) {
    if (mode != 0) (void)take_mouse_warp();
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
