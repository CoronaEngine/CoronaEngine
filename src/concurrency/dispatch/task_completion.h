#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <stdexcept>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace Corona::Dispatch {

// One owner executes the task, one requester consumes its result. Execution and
// cancellation share the lock so a late cancellation cannot orphan a side effect.
// The callback must not re-enter this completion. The channel owns wait policy.
template <typename T>
class TaskCompletion {
   public:
    using Value = T;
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
            exception_ = std::current_exception();
            result_.error = error.what();
        } catch (...) {
            exception_ = std::current_exception();
            result_.error = "unknown exception while executing task";
        }
        finish(lock, State::Settled);
        return true;
    }

    bool complete(T value) {
        return apply([&] { return std::move(value); });
    }

    bool fail_exception(std::exception_ptr exception) {
        return apply([&]() -> T { std::rethrow_exception(exception); });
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

    void wait() const {
        std::unique_lock lock(mutex_);
        ready_.wait(lock, [this] { return state_ != State::Pending; });
    }

    [[nodiscard]] bool ready() const {
        std::lock_guard lock(mutex_);
        return state_ != State::Pending;
    }

    [[nodiscard]] bool wait_for(std::chrono::milliseconds slice) const {
        std::unique_lock lock(mutex_);
        return ready_.wait_for(lock, slice, [this] { return state_ != State::Pending; });
    }

    [[nodiscard]] bool wait_until(std::chrono::steady_clock::time_point deadline) const {
        std::unique_lock lock(mutex_);
        return ready_.wait_until(lock, deadline, [this] { return state_ != State::Pending; });
    }

    // Shared consumers copy the result. Exclusive consumers use take_result instead.
    [[nodiscard]] std::optional<T> peek() const {
        std::lock_guard lock(mutex_);
        return result_.value;
    }

    [[nodiscard]] T get() const {
        std::unique_lock lock(mutex_);
        ready_.wait(lock, [this] { return state_ != State::Pending; });
        if (exception_) std::rethrow_exception(exception_);
        if (!result_.value) throw std::runtime_error(result_.error);
        return *result_.value;
    }

    // Consume a move-only value and preserve the exception from the worker.
    [[nodiscard]] T take() {
        std::unique_lock lock(mutex_);
        ready_.wait(lock, [this] { return state_ != State::Pending; });
        if (exception_) std::rethrow_exception(exception_);
        if (!result_.value) throw std::runtime_error(result_.error);
        return std::move(*std::exchange(result_.value, std::nullopt));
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
        ready_.notify_all();
    }

    const std::uint64_t id_;
    mutable std::mutex mutex_;
    mutable std::condition_variable ready_;
    State state_{State::Pending};
    Result result_;
    std::exception_ptr exception_;
};

}  // namespace Corona::Dispatch
