#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace Corona::Dispatch {

// Value snapshots are safe to pass across threads. The owning channel guards
// each transition with the same lock as the associated queue or snapshot.
// These are ordered watermarks, not counts of successful side effects.
class ExecutionProgress {
   public:
    std::uint64_t submit() noexcept { return ++submitted_; }
    void begin_apply() noexcept { batch_ = submitted_; }
    void finish_apply() noexcept { applied_ = batch_; }
    void publish() noexcept { published_ = applied_; }

    [[nodiscard]] std::uint64_t submitted() const noexcept { return submitted_; }
    [[nodiscard]] std::uint64_t applied() const noexcept { return applied_; }
    [[nodiscard]] std::uint64_t published() const noexcept { return published_; }

   private:
    std::uint64_t submitted_{0};
    std::uint64_t batch_{0};
    std::uint64_t applied_{0};
    std::uint64_t published_{0};
};

// A shared wakeup for a runtime's independent channels. Publish the state and
// release channel locks BEFORE notifying. The mutex closes the gap between a
// waiter's final predicate check and entering the condition-variable wait.
class ProgressSignal {
   public:
    void notify() {
        {
            std::lock_guard lock(mutex_);
        }
        changed_.notify_all();
    }

    template <typename Ready>
    [[nodiscard]] bool wait_until(std::chrono::steady_clock::time_point deadline, Ready ready) {
        std::unique_lock lock(mutex_);
        return changed_.wait_until(lock, deadline, ready);
    }

   private:
    std::mutex mutex_;
    std::condition_variable changed_;
};

}  // namespace Corona::Dispatch
