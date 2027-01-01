#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#if defined(_WIN32)
#include <thread>
#endif

namespace Corona::Html {

// One-shot wakeup for a loop that owns its own wait. CEF timers, commands
// and frame returns may request work from any thread.
class HtmlScheduler final {
   public:
    void schedule(std::int64_t delay_ms);
    void wake();
    void begin_pump();
    std::chrono::milliseconds prepare_wait(std::chrono::milliseconds limit, std::function<void()> notify);
    void stop();

   private:
    using Clock = std::chrono::steady_clock;
    void notify_if_earlier(std::unique_lock<std::mutex>& lock);

    std::mutex mutex_;
    std::condition_variable completed_;
    Clock::time_point timer_ = Clock::time_point::max();
    Clock::time_point sleeping_until_{};
    std::function<void()> notify_;
    unsigned notifying_ = 0;
    bool pending_ = false;
    bool stopped_ = false;
};

#if defined(_WIN32)
// The entire CEF lifetime belongs to one thread, including the external
// message pump. A separate wait is used for notifications to the SDL host.
class HtmlThread final {
   public:
    bool start(HtmlScheduler& work, std::function<bool()> initialize,
               std::function<void()> pump, std::function<void()> shutdown);
    void join();

   private:
    std::jthread thread_;
};
#endif

}  // namespace Corona::Html
