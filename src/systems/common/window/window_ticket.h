#pragma once

#include <chrono>
#include <memory>
#include <string>

namespace Corona {

/** Immutable acknowledgement published by a window operation. */
struct WindowResult {
    enum class Status {
        Succeeded,
        Failed,
        Cancelled,
    };

    explicit WindowResult(Status result_status, std::string result_message = {});

    const Status status;
    const std::string message;

    friend bool operator==(const WindowResult&, const WindowResult&) = default;
};

/**
 * Copyable handle to one shared completion.
 *
 * Copies may cross threads in events. The first try_complete() call wins and
 * fixes the immutable result for every copy; later completions return false.
 */
class WindowTicket {
   public:
    using Clock = std::chrono::steady_clock;
    using Deadline = Clock::time_point;

    WindowTicket();
    WindowTicket(const WindowTicket&) = default;
    WindowTicket& operator=(const WindowTicket&) = default;

    bool try_complete(WindowResult::Status status,
                      std::string message = {}) const;
    bool succeed() const;
    bool fail(std::string message) const;
    bool cancel(std::string message = {}) const;

    [[nodiscard]] bool is_ready() const;
    [[nodiscard]] std::shared_ptr<const WindowResult> result() const;
    [[nodiscard]] bool wait_until(Deadline deadline) const;

   private:
    struct SharedState;
    std::shared_ptr<SharedState> state_;
};

}  // namespace Corona
