#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace Corona::Kernel {

// One owner executes the task, one requester consumes its result. Execution and
// cancellation share the lock so a late cancellation cannot orphan a side effect.
// The callback must not re-enter this completion. The channel owns wait policy.
template <typename T>
class TaskCompletion {
   public:
    struct Result {
        std::optional<T> value;
        std::string error;
        [[nodiscard]] bool ok() const noexcept { return value.has_value(); }
    };

    explicit TaskCompletion(std::uint64_t id) noexcept : id_(id) {}
    [[nodiscard]] std::uint64_t id() const noexcept { return id_; }

    template <typename Apply>
    bool apply(Apply&& action) {
        std::unique_lock lock(mutex_);
        if (state_ != State::Pending) return false;
        try {
            result_.value.emplace(std::forward<Apply>(action)());
        } catch (const std::exception& error) {
            result_.error = error.what();
        } catch (...) {
            result_.error = "unknown exception while executing task";
        }
        finish(lock, State::Settled);
        return true;
    }

    bool settle_failure(std::string reason) {
        return reject(State::Settled, std::move(reason));
    }

    bool abandon(std::string reason) {
        return reject(State::Abandoned, std::move(reason));
    }

    [[nodiscard]] bool abandoned() const {
        std::lock_guard lock(mutex_);
        return state_ == State::Abandoned;
    }

    [[nodiscard]] bool wait_for(std::chrono::milliseconds slice) {
        std::unique_lock lock(mutex_);
        return ready_.wait_for(lock, slice, [this] { return state_ != State::Pending; });
    }

    // Single receiver. Move even large or move-only results out exactly once.
    [[nodiscard]] Result take_result() {
        std::unique_lock lock(mutex_);
        ready_.wait(lock, [this] { return state_ != State::Pending; });
        return std::exchange(result_, Result{});
    }

   private:
    enum class State { Pending, Settled, Abandoned };

    bool reject(State state, std::string reason) {
        std::unique_lock lock(mutex_);
        if (state_ != State::Pending) return false;
        result_.error = std::move(reason);
        finish(lock, state);
        return true;
    }

    void finish(std::unique_lock<std::mutex>& lock, State state) {
        state_ = state;
        lock.unlock();
        ready_.notify_one();
    }

    const std::uint64_t id_;
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    State state_{State::Pending};
    Result result_;
};

}  // namespace Corona::Kernel
