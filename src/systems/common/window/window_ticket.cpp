#include "window_ticket.h"

#include <condition_variable>
#include <mutex>
#include <utility>

namespace Corona {

WindowResult::WindowResult(Status result_status, std::string result_message)
    : status(result_status), message(std::move(result_message)) {}

struct WindowTicket::SharedState {
    std::mutex mutex;
    std::condition_variable completed;
    std::shared_ptr<const WindowResult> result;
};

WindowTicket::WindowTicket()
    : state_(std::make_shared<SharedState>()) {}

bool WindowTicket::try_complete(WindowResult::Status status, std::string message) const {
    auto completion =
        std::make_shared<const WindowResult>(status, std::move(message));
    {
        std::lock_guard lock(state_->mutex);
        if (state_->result) {
            return false;
        }
        state_->result = std::move(completion);
    }
    state_->completed.notify_all();
    return true;
}

bool WindowTicket::succeed() const {
    return try_complete(WindowResult::Status::Succeeded);
}

bool WindowTicket::fail(std::string message) const {
    return try_complete(WindowResult::Status::Failed, std::move(message));
}

bool WindowTicket::cancel(std::string message) const {
    return try_complete(WindowResult::Status::Cancelled, std::move(message));
}

bool WindowTicket::is_ready() const {
    std::lock_guard lock(state_->mutex);
    return state_->result != nullptr;
}

std::shared_ptr<const WindowResult> WindowTicket::result() const {
    std::lock_guard lock(state_->mutex);
    return state_->result;
}

bool WindowTicket::wait_until(Deadline deadline) const {
    std::unique_lock lock(state_->mutex);
    return state_->completed.wait_until(
        lock, deadline, [this]() { return state_->result != nullptr; });
}

}  // namespace Corona
