#include <kernel/event/i_event_stream.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <future>
#include <thread>
#include <vector>

using namespace Corona::Kernel;
using namespace std::chrono_literals;

namespace {
int failures = 0;
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #expr); ++failures; } } while (false)

void test_lifetime() {
    auto stream = create_event_stream<int>();
    auto first = stream->subscribe();
    auto second = stream->subscribe();
    CHECK(stream->subscriber_count() == 2);
    first = std::move(second);
    CHECK(!second.is_valid() && first.is_valid());
    CHECK(stream->subscriber_count() == 1);
    {
        auto temporary = stream->subscribe();
        CHECK(stream->subscriber_count() == 2);
    }
    CHECK(stream->subscriber_count() == 1);
    first.close();
    first.close();
    CHECK(!first.is_valid() && stream->subscriber_count() == 0);
    auto survivor = stream->subscribe();
    stream.reset();
    CHECK(!survivor.is_valid() && !survivor.wait_for(1ms));
}

void test_backpressure() {
    EventStream<int> stream;
    auto latest = stream.subscribe({1, BackpressurePolicy::DropOldest});
    auto oldest = stream.subscribe({1, BackpressurePolicy::DropNewest});
    stream.publish(1);
    stream.publish(2);
    CHECK(latest.try_pop() == 2 && !latest.try_pop());
    CHECK(oldest.try_pop() == 1 && !oldest.try_pop());
    CHECK(!oldest.wait_for(1ms));

    auto bounded = create_event_stream<int>(1);
    auto blocked = bounded->subscribe();
    bounded->publish(1);
    std::promise<void> started;
    auto publisher = std::async(std::launch::async, [&] {
        started.set_value();
        bounded->publish(2);
    });
    started.get_future().wait();
    CHECK(publisher.wait_for(10ms) == std::future_status::timeout);
    blocked = EventSubscription<int>{};
    CHECK(publisher.wait_for(2s) == std::future_status::ready);
    publisher.get();
    CHECK(bounded->subscriber_count() == 0);
}

void test_close_waiter() {
    EventStream<int> stream;
    auto token = stream.subscribe();
    auto reader = std::async(std::launch::async, [&] { return token.wait(); });
    CHECK(reader.wait_for(10ms) == std::future_status::timeout);
    token.close();
    CHECK(reader.wait_for(2s) == std::future_status::ready);
    CHECK(!reader.get());
}

void test_parallel_registration() {
    auto registry = create_event_stream_registry();
    auto stream = registry->get_stream<int>();
    std::vector<EventSubscription<int>> tokens(32);
    std::vector<std::thread> threads;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        threads.emplace_back([&, i] { tokens[i] = registry->get_stream<int>()->subscribe(); });
    }
    for (auto& thread : threads) thread.join();
    CHECK(stream->subscriber_count() == tokens.size());
    stream->publish(42);
    for (auto& token : tokens) CHECK(token.try_pop() == 42);
    tokens.clear();
    CHECK(stream->subscriber_count() == 0);
}
}  // namespace

int main() {
    test_lifetime();
    test_backpressure();
    test_close_waiter();
    test_parallel_registration();
    return failures ? 1 : 0;
}
