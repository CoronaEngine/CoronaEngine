#include <concurrency/thread_pool.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <thread>

using namespace Corona::Concurrency;
using namespace std::chrono_literals;

#define CHECK(test) do { if (!(test)) throw std::runtime_error(#test); } while (false)

namespace {

void test_parallel_batch() {
    ThreadPool pool;
    CHECK(pool.configure({.workers = 3, .realtime_workers = 1}));
    const auto owner = std::this_thread::get_id();
    std::promise<void> caller, worker;
    auto caller_ready = caller.get_future().share();
    auto worker_ready = worker.get_future().share();
    std::atomic<int> seen{0};
    pool.parallel_for(TaskClass::Compute, 2, [&](std::size_t) {
        if (std::this_thread::get_id() == owner) {
            caller.set_value();
            CHECK(worker_ready.wait_for(2s) == std::future_status::ready);
        } else {
            worker.set_value();
            CHECK(caller_ready.wait_for(2s) == std::future_status::ready);
        }
        ++seen;
    }, 2);
    CHECK(seen == 2);
    CHECK(pool.stats().submitted[static_cast<std::size_t>(TaskClass::Compute)] == 1);

    std::array<std::atomic<int>, 105> hits{};
    pool.parallel_for(TaskClass::Background, hits.size(),
                      [&, token = std::make_unique<int>(1)](std::size_t i) { hits.at(i) += *token; });
    for (auto& hit : hits) CHECK(hit == 1);

    std::size_t serial = 0;
    pool.parallel_for(TaskClass::Compute, 7, [&](std::size_t i) {
        CHECK(std::this_thread::get_id() == owner);
        CHECK(serial++ == i);
    }, 1);
    CHECK(serial == 7);
    pool.parallel_for(TaskClass::Compute, 0, [](std::size_t) { CHECK(false); });
}

void test_nested_and_saturated() {
    ThreadPool pool;
    CHECK(pool.configure({.workers = 1}));
    auto one = pool.submit(TaskClass::Compute, [&] {
        const auto worker = std::this_thread::get_id();
        int hits = 0;
        pool.parallel_for(TaskClass::Compute, 4, [&](std::size_t) {
            pool.parallel_for(TaskClass::Compute, 3, [&](std::size_t) {
                CHECK(std::this_thread::get_id() == worker);
                ++hits;
            });
        });
        return hits;
    });
    CHECK(one.get() == 12);

    std::promise<void> entered, release;
    auto gate = release.get_future().share();
    auto blocked = pool.submit(TaskClass::Compute, [&] {
        entered.set_value();
        CHECK(gate.wait_for(3s) == std::future_status::ready);
    });
    entered.get_future().get();
    // A queued helper must not make the caller wait for unrelated busy workers.
    std::atomic<int> n{0};
    pool.parallel_for(TaskClass::Compute, 8, [&](std::size_t) { ++n; });
    release.set_value();
    blocked.get();
    pool.stop();
    CHECK(n == 8);
}

void test_exceptions_and_stop() {
    ThreadPool pool;
    CHECK(pool.configure({.workers = 2, .realtime_workers = 0}));
    const auto owner = std::this_thread::get_id();
    // Exercise both directions. The other callback must finish before the exception escapes.
    for (const bool fail_on_owner : {false, true}) {
        std::promise<void> entered, throwing;
        auto ready = entered.get_future().share();
        auto failing = throwing.get_future().share();
        std::atomic<bool> finished{false};
        bool failed = false;
        try {
            pool.parallel_for(TaskClass::Compute, 2, [&](std::size_t) {
                if ((std::this_thread::get_id() == owner) == fail_on_owner) {
                    CHECK(ready.wait_for(2s) == std::future_status::ready);
                    throwing.set_value();
                    throw std::invalid_argument("batch");
                }
                entered.set_value();
                CHECK(failing.wait_for(2s) == std::future_status::ready);
                std::this_thread::sleep_for(5ms);
                finished = true;
            });
        } catch (const std::invalid_argument&) { failed = true; }
        CHECK(failed && finished);
    }
    CHECK(pool.submit(TaskClass::Compute, [] { return 42; }).get() == 42);
    pool.stop();
    bool rejected = false, invoked = false;
    try { pool.parallel_for(TaskClass::Compute, 1, [&](std::size_t) { invoked = true; }); }
    catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected && !invoked);
}

void test_stop_and_join(bool from_worker) {
    ThreadPool pool;
    CHECK(pool.configure({.workers = 1}));
    std::promise<void> begin_stop, requested, release;
    auto begin = begin_stop.get_future().share();
    auto gate = release.get_future().share();
    auto request_stop = [&] {
        begin.wait();
        pool.stop();
        requested.set_value();
        CHECK(gate.wait_for(2s) == std::future_status::ready);
    };
    auto task = from_worker ? pool.submit(TaskClass::Compute, request_stop)
                            : std::async(std::launch::async, [&] {
                                  pool.parallel_for(TaskClass::Compute, 1, [&](std::size_t) { request_stop(); });
                              });
    auto queued = pool.submit(TaskClass::Background, [] { return 7; });
    begin_stop.set_value();
    requested.get_future().get();
    CHECK(!pool.submit_void(TaskClass::Realtime, [] {}));
    auto join = std::async(std::launch::async, [&] { pool.stop(); });
    auto join_again = std::async(std::launch::async, [&] { pool.stop(); });
    CHECK(join.wait_for(5ms) == std::future_status::timeout);
    CHECK(join_again.wait_for(5ms) == std::future_status::timeout);
    release.set_value();
    join.get();
    join_again.get();
    task.get();
    CHECK(queued.get() == 7);
}

void test_group_rejected_capture() {
    struct ThrowOnCopy {
        ThrowOnCopy() = default;
        ThrowOnCopy(const ThrowOnCopy&) { throw std::invalid_argument("capture"); }
        void operator()() const {}
    } fn;
    TaskGroup group;
    bool failed = false;
    try { group.submit(TaskClass::Compute, fn); }
    catch (const std::invalid_argument&) { failed = true; }
    CHECK(failed && group.pending() == 0);
}

void test_shutdown() {
    auto& pool = ThreadPool::instance();
    PoolConfig config{};
    config.workers = 2;
    config.realtime_workers = 1;
    CHECK(pool.configure(config));

    // Keep the only background worker busy through the shutdown notification.
    // The realtime worker cannot take the second task and must be able to exit.
    auto first = pool.submit(TaskClass::Background, [&pool] {
        while (pool.stats().workers != 0) std::this_thread::yield();
        std::this_thread::sleep_for(50ms);
    });
    auto second = pool.submit(TaskClass::Background, [] { return 42; });
    pool.stop();
    first.get();
    CHECK(second.get() == 42);
    TaskGroup group;
    CHECK(!group.submit(TaskClass::Compute, [] {}));
    CHECK(group.pending() == 0);
}

}  // namespace

int main() {
    try {
        test_parallel_batch();
        test_nested_and_saturated();
        test_exceptions_and_stop();
        test_stop_and_join(true);
        test_stop_and_join(false);
        test_group_rejected_capture();
        test_shutdown();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Thread pool check failed: %s\n", e.what());
        return 1;
    }
    return 0;
}
