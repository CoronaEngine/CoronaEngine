#include "window_ticket.h"

#include <concurrency/dispatch.h>
#include <utility>

namespace Corona {

WindowResult::WindowResult(Status result_status, std::string result_message)
    : status(result_status), message(std::move(result_message)) {}

struct WindowTicket::SharedState {
    Dispatch::TaskCompletion<std::shared_ptr<const WindowResult>> completion{0};
};

WindowTicket::WindowTicket()
    : state_(std::make_shared<SharedState>()) {}

bool WindowTicket::try_complete(WindowResult::Status status, std::string message) const {
    return state_->completion.complete(std::make_shared<const WindowResult>(status, std::move(message)));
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
    return result() != nullptr;
}

std::shared_ptr<const WindowResult> WindowTicket::result() const {
    return state_->completion.peek().value_or(nullptr);
}

bool WindowTicket::wait_until(Deadline deadline) const {
    return state_->completion.wait_until(deadline);
}

}  // namespace Corona
