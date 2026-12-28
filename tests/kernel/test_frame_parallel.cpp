// FrameParallel 行为契约测试：串行回退、覆盖性、真实并发、异常恢复、嵌套调用。

#include <kernel/system/frame_parallel.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check_impl(bool ok, const char* text, const char* file, int line) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "  [FAIL] %s:%d: %s\n", file, line, text);
    }
}

#define CHECK(cond) check_impl((cond), #cond, __FILE__, __LINE__)

void test_serial_fallback_runs_on_caller() {
    Corona::Kernel::FrameParallel serial{0};
    CHECK(!serial.enabled());
    CHECK(serial.worker_count() == 0);
    CHECK(serial.active_thread_limit() == 1);

    const auto caller = std::this_thread::get_id();
    std::atomic<int> off_thread{0};
    std::vector<int> visited(257, 0);
    serial.parallel_for(visited.size(), [&](std::size_t begin, std::size_t end) {
        if (std::this_thread::get_id() != caller) ++off_thread;
        CHECK(begin == 0 && end == visited.size());
        for (std::size_t i = begin; i < end; ++i) {
            visited[i] += 1;
        }
    });
    CHECK(off_thread.load() == 0);
    for (int count : visited) CHECK(count == 1);
}

void test_parallel_for_visits_every_index() {
    Corona::Kernel::FrameParallel pool{3};
    CHECK(pool.enabled());
    CHECK(pool.worker_count() == 3);
    CHECK(pool.active_thread_limit() == 4);

    constexpr std::size_t kCount = 10007;
    for (int round = 0; round < 8; ++round) {
        std::vector<int> visited(kCount, 0);
        pool.parallel_for(kCount, 7, [&](std::size_t begin, std::size_t end) {
            CHECK(begin < end && end <= kCount);
            for (std::size_t i = begin; i < end; ++i) {
                visited[i] = round + 1;
            }
        });
        const auto mismatches = std::count_if(visited.begin(), visited.end(),
                                              [round](int value) { return value != round + 1; });
        CHECK(mismatches == 0);
    }

    pool.parallel_for(0, [](std::size_t, std::size_t) { CHECK(false); });
    std::vector<int> single(1, 0);
    pool.parallel_for(single.size(), [&](std::size_t begin, std::size_t end) {
        CHECK(begin == 0 && end == 1);
        single[0] = 1;
    });
    CHECK(single[0] == 1);
}

void test_parallel_for_actually_runs_concurrently() {
    Corona::Kernel::FrameParallel pool{2};
    std::atomic<int> arrived{0};
    std::atomic<bool> overlapped{false};
    pool.parallel_for(2, 1, [&](std::size_t, std::size_t) {
        const int current = arrived.fetch_add(1, std::memory_order_acq_rel) + 1;
        if (current >= 2) {
            overlapped.store(true, std::memory_order_release);
            return;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
        while (arrived.load(std::memory_order_acquire) < 2 &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        overlapped.store(arrived.load(std::memory_order_acquire) >= 2,
                         std::memory_order_release);
    });
    CHECK(overlapped.load(std::memory_order_acquire));
    CHECK(arrived.load() == 2);
}

void test_exception_is_rethrown_and_pool_recovers() {
    Corona::Kernel::FrameParallel pool{2};
    std::atomic<int> touched{0};
    bool caught = false;
    try {
        pool.parallel_for(1000, 1, [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) {
                touched.fetch_add(1, std::memory_order_relaxed);
                if (i == 500) throw std::runtime_error("chunk failure");
            }
        });
    } catch (const std::runtime_error& error) {
        caught = true;
        CHECK(std::string{error.what()}.find("chunk failure") != std::string::npos);
    }
    CHECK(caught);
    CHECK(touched.load() > 0);

    long long total = 0;
    std::vector<long long> partial(64, 0);
    pool.parallel_for(64, 1, [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) partial[i] = static_cast<long long>(i + 1);
    });
    total = std::accumulate(partial.begin(), partial.end(), 0LL);
    CHECK(total == 64LL * 65LL / 2LL);
}

void test_nested_parallel_for_inlines() {
    Corona::Kernel::FrameParallel pool{2};
    std::vector<long long> values(64, 0);
    pool.parallel_for(8, 1, [&](std::size_t begin, std::size_t end) {
        for (std::size_t outer = begin; outer < end; ++outer) {
            pool.parallel_for(8, 1, [&](std::size_t inner_begin, std::size_t inner_end) {
                for (std::size_t inner = inner_begin; inner < inner_end; ++inner) {
                    values[outer * 8 + inner] = static_cast<long long>(outer * 8 + inner + 1);
                }
            });
        }
    });
    const long long total = std::accumulate(values.begin(), values.end(), 0LL);
    CHECK(total == 64LL * 65LL / 2LL);
}

void test_worker_budget_defaults_are_bounded() {
    const std::size_t workers = Corona::Kernel::FrameParallel::default_worker_count();
    if (std::getenv("CORONA_FRAME_WORKERS") == nullptr) {
        CHECK(workers + 1 <= Corona::Kernel::FrameParallel::kDefaultMaxActiveThreads);
        const auto hardware = std::thread::hardware_concurrency();
        if (hardware <= 2) CHECK(workers == 0);
    }
}

}  // namespace

int main() {
    std::printf("== FrameParallel tests ==\n");
    test_serial_fallback_runs_on_caller();
    test_parallel_for_visits_every_index();
    test_parallel_for_actually_runs_concurrently();
    test_exception_is_rethrown_and_pool_recovers();
    test_nested_parallel_for_inlines();
    test_worker_budget_defaults_are_bounded();
    if (g_failures == 0) {
        std::printf("OK: %d checks passed\n", g_checks);
        return 0;
    }
    std::printf("FAILED: %d of %d checks failed\n", g_failures, g_checks);
    return 1;
}
