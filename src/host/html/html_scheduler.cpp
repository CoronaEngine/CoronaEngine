#include "html_scheduler.h"

#include <algorithm>
#include <utility>
#if defined(_WIN32)
#include <future>
#include <memory>
#include <windows.h>
#endif

namespace Corona::Html {
using namespace std::chrono_literals;

void HtmlScheduler::notify_if_earlier(std::unique_lock<std::mutex>& lock) {
    if (!notify_ || (!pending_ && timer_ >= sleeping_until_)) return;
    auto notify = std::exchange(notify_, {});
    ++notifying_;
    lock.unlock();
    notify();
    lock.lock();
    if (--notifying_ == 0) completed_.notify_all();
}

void HtmlScheduler::schedule(std::int64_t delay_ms) {
    std::unique_lock lock(mutex_);
    if (stopped_) return;
    // CEF replaces its previous timer. This cannot cancel queued host work.
    // Saturate before converting an arbitrarily large delay to clock ticks.
    const auto now = Clock::now();
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::time_point::max() - now);
    timer_ = now + std::clamp(std::chrono::milliseconds(delay_ms), 0ms, remaining);
    notify_if_earlier(lock);
}

void HtmlScheduler::wake() {
    std::unique_lock lock(mutex_);
    if (stopped_) return;
    pending_ = true;
    notify_if_earlier(lock);
}

void HtmlScheduler::begin_pump() {
    std::lock_guard lock(mutex_);
    notify_ = {};
    pending_ = false;
    if (timer_ <= Clock::now()) timer_ = Clock::time_point::max();
}

std::chrono::milliseconds HtmlScheduler::prepare_wait(std::chrono::milliseconds limit, std::function<void()> notify) {
    std::lock_guard lock(mutex_);
    notify_ = {};
    const auto now = Clock::now();
    if (stopped_ || pending_ || timer_ <= now || limit <= 0ms) return 0ms;
    // Arm while checking the deadline. A producer racing the native wait will
    // either shorten the timeout here or queue a native event before it sleeps.
    sleeping_until_ = std::min(timer_, now + limit);
    notify_ = std::move(notify);
    return std::chrono::ceil<std::chrono::milliseconds>(sleeping_until_ - now);
}

void HtmlScheduler::stop() {
    std::unique_lock lock(mutex_);
    stopped_ = true;
    notify_ = {};
    completed_.wait(lock, [this] { return notifying_ == 0; });
}

#if defined(_WIN32)
bool HtmlThread::start(HtmlScheduler& work, std::function<bool()> initialize,
                       std::function<void()> pump, std::function<void()> shutdown) {
    std::promise<bool> ready;
    auto result = ready.get_future();
    thread_ = std::jthread([&work, ready = std::move(ready), initialize = std::move(initialize),
                            pump = std::move(pump), shutdown = std::move(shutdown)](std::stop_token stop) mutable {
        // The auto-reset event remembers a wake that races entry to the Win32 wait.
        const std::unique_ptr<void, decltype(&CloseHandle)> wake_event(
            CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle);
        const HANDLE event = wake_event.get();
        try {
            if (!event || !initialize()) {
                ready.set_value(false);
                return;
            }
        } catch (...) {
            ready.set_exception(std::current_exception());
            return;
        }
        ready.set_value(true);
        {
            std::stop_callback on_stop(stop, [event] { SetEvent(event); });
            while (!stop.stop_requested()) {
                pump();
                // Follow CEF's external pump sample: bound the fallback delay
                // even when there is no scheduled task. Native messages,
                // commands and earlier CEF deadlines interrupt this wait.
                constexpr auto max_delay = 1000ms / 30;
                const auto wait = work.prepare_wait(max_delay, [event] { SetEvent(event); });
                if (stop.stop_requested()) break;
                if (wait > 0ms) {
                    MsgWaitForMultipleObjectsEx(1, &event, static_cast<DWORD>(wait.count()),
                                                QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                }
            }
        }
        // Disarm and join any in-flight notification before destroying its handle.
        work.stop();
        shutdown();
    });
    if (result.get()) return true;
    thread_.join();
    return false;
}

void HtmlThread::join() {
    if (!thread_.joinable()) return;
    thread_.request_stop();
    thread_.join();
}
#endif

}  // namespace Corona::Html
