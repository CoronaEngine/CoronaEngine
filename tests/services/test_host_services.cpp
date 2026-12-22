#include <services/host_services/host_commands.h>
#include <services/host_services/input_queue.h>
#include <services/host_services/signal_mailbox.h>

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

    // Signal mailbox: FIFO drain and one-shot settled results.
    auto& mailbox = SignalMailbox::instance();
    const auto first_id = mailbox.post("alpha", nlohmann::json::object());
    const auto second_id = mailbox.post("beta", nlohmann::json::array());
    CHECK(first_id != 0);
    CHECK(second_id != 0);
    CHECK(mailbox.pending() >= 2);
    const auto first = mailbox.take();
    CHECK(first.has_value());
    CHECK(first && first->id == first_id);
    CHECK(first && first->name == "alpha");
    const auto second = mailbox.take();
    CHECK(second.has_value());
    CHECK(second && second->id == second_id);
    CHECK(second && second->payload.is_array());
    mailbox.settle(first_id, true, {{"ok", true}});
    const auto results = mailbox.drain_results();
    CHECK(results.size() == 1);
    CHECK(!results.empty() && results.front().id == first_id && results.front().ok);
    CHECK(mailbox.drain_results().empty());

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
