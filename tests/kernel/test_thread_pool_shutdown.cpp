#include <concurrency/thread_pool.h>

#include <chrono>
#include <thread>

int main() {
    using namespace Corona::Concurrency;
    auto& pool = ThreadPool::instance();
    PoolConfig config{};
    config.workers = 2;
    config.realtime_workers = 1;
    if (!pool.configure(config)) return 1;

    // Keep the only background worker busy through the shutdown notification.
    // The realtime worker cannot take the second task and must be able to exit.
    auto first = pool.submit(TaskClass::Background, [&pool] {
        while (pool.stats().workers != 0) std::this_thread::yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    });
    auto second = pool.submit(TaskClass::Background, [] { return 42; });
    pool.stop();
    first.get();
    return second.get() == 42 ? 0 : 1;
}
