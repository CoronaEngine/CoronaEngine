#include <services/host_services/host_commands.h>
#include <services/host_services/input_queue.h>

#include <atomic>
#include <cstdio>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

}  // namespace

int main() {
    using namespace Corona::Host;

    InputEvent motion;
    motion.kind = "mouse";
    motion.event = "move";
    motion.dx = 1.5;
    for (int i = 0; i < 1000; ++i) {
        motion.x = i;
        enqueue_input_event(motion);
    }
    InputEvent button;
    button.kind = "mouse";
    button.event = "down";
    enqueue_input_event(button);
    enqueue_input_event(motion);
    enqueue_input_event(motion, [] { return false; });
    enqueue_input_event(motion);
    const auto samples = drain_input_events();
    CHECK(samples.size() == 4 && samples[0].dx == 1500 && samples[0].x == 999 &&
          samples[1].event == "down" && samples[2].dx == 1.5 && samples[3].dx == 1.5);

    motion.device_id = 1;
    enqueue_input_event(motion);
    motion.device_id = 2;
    enqueue_input_event(motion);
    motion.modifier_mask = 1;
    enqueue_input_event(motion);
    motion.timestamp_ns = 32;
    enqueue_input_event(motion);
    const auto separate = drain_input_events();
    CHECK(separate.size() == 3 && separate.back().timestamp_ns == 32 && separate.back().dx == 3);

    // Alternating devices defeat motion coalescing. Leave room for releases.
    const auto before = input_stats();
    for (unsigned i = 0; i < before.capacity * 2; ++i) {
        motion.device_id = i % 2;
        enqueue_input_event(motion);
    }
    InputEvent release;
    release.kind = "keyUp";
    release.code = "KeyW";
    enqueue_input_event(release);
    const auto pressure = input_stats();
    CHECK(pressure.queue_size <= pressure.capacity && pressure.events_dropped > before.events_dropped);
    CHECK(pressure.queue_peak >= pressure.queue_size && pressure.events_merged > 0);
    const auto retained = drain_input_events();
    CHECK(!retained.empty() && retained.back().kind == "keyUp");
    CHECK(input_stats().queue_size == 0 && input_stats().events_processed >= retained.size());

    // No replaceable events remain. Cancel state before accepting more edges.
    for (unsigned i = 0; i <= before.capacity; ++i) enqueue_input_event(release);
    const auto recovered = drain_input_events();
    CHECK(recovered.size() == 2 && recovered.front().kind == "reset" && recovered.back().kind == "keyUp");
    CHECK(input_stats().overflow_resets == before.overflow_resets + 1);

    // Input queue: concurrent producers and one consumer must preserve every event once.
    constexpr int kProducers = 4;
    constexpr int kEventsPerProducer = 1000;
    constexpr int kTotalEvents = kProducers * kEventsPerProducer;
    std::atomic<int> producers_done{0};
    std::atomic<bool> stop_consumer{false};
    std::vector<std::string> seen;
    std::thread consumer([&] {
        while (!stop_consumer.load(std::memory_order_acquire)) {
            for (auto& event : drain_input_events()) {
                seen.push_back(std::move(event.code));
            }
            std::this_thread::yield();
        }
        for (auto& event : drain_input_events()) {
            seen.push_back(std::move(event.code));
        }
    });

    std::vector<std::thread> producers;
    for (int producer = 0; producer < kProducers; ++producer) {
        producers.emplace_back([producer, &producers_done] {
            for (int index = 0; index < kEventsPerProducer; ++index) {
                InputEvent event;
                event.kind = "keyDown";
                event.code = std::to_string(producer) + ":" + std::to_string(index);
                enqueue_input_event(std::move(event));
            }
            producers_done.fetch_add(1);
        });
    }
    for (auto& producer : producers) {
        producer.join();
    }
    stop_consumer.store(true, std::memory_order_release);
    consumer.join();
    for (auto& event : drain_input_events()) {
        seen.push_back(std::move(event.code));
    }

    CHECK(static_cast<int>(seen.size()) == kTotalEvents);
    const std::set<std::string> unique(seen.begin(), seen.end());
    CHECK(static_cast<int>(unique.size()) == kTotalEvents);

    set_game_input_mode(2);
    CHECK(game_input_mode() == 2);
    set_game_input_mode(0);
    CHECK(game_input_mode() == 0);

    int calls = 0;
    request_show_window();
    CHECK(calls == 0);
    set_show_window_handler([&calls] { ++calls; });
    request_show_window();
    CHECK(calls == 1);
    set_show_window_handler({});
    request_show_window();
    CHECK(calls == 1);

    if (g_failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    return 0;
}
