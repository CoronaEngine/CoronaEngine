#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

#include "systems/common/cpu_frame_mailbox.h"
#include "systems/common/image/presentation_events.h"
#include <systems/common/window/window_events.h>

namespace {

using namespace std::chrono_literals;
using Corona::WindowResult;
using Corona::WindowTicket;

static_assert(std::is_copy_constructible_v<WindowTicket>);
static_assert(std::is_copy_assignable_v<WindowTicket>);
static_assert(std::is_const_v<decltype(WindowResult::status)>);
static_assert(std::is_const_v<decltype(WindowResult::message)>);

[[noreturn]] void fail(std::string_view message) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
}

void expect(bool condition, std::string_view message) {
    if (!condition) {
        fail(message);
    }
}

void expect_result(const std::shared_ptr<const WindowResult>& result,
                   WindowResult::Status status,
                   std::string_view message,
                   std::string_view failure_message) {
    expect(result != nullptr, failure_message);
    expect(result->status == status, failure_message);
    expect(result->message == message, failure_message);
}

void completion_ticket_is_copyable_thread_safe_and_idempotent() {
    WindowTicket ticket;
    WindowTicket copy = ticket;
    std::atomic<int> winners{0};
    std::vector<std::thread> contenders;

    for (int index = 0; index < 8; ++index) {
        contenders.emplace_back([copy, index, &winners]() mutable {
            if (copy.try_complete(WindowResult::Status::Failed,
                                  "failure-" + std::to_string(index))) {
                winners.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    for (auto& contender : contenders) {
        contender.join();
    }

    expect(winners.load(std::memory_order_relaxed) == 1,
           "exactly one concurrent completion should win");
    const auto first_result = ticket.result();
    expect(first_result != nullptr,
           "all ticket copies should observe the winning completion");
    expect(first_result->status == WindowResult::Status::Failed,
           "the winning status should be retained");
    expect(first_result->message.starts_with("failure-"),
           "the winning message should be retained");
    const WindowResult expected{first_result->status, first_result->message};
    expect(*first_result == expected,
           "completion payloads should support value equality queries");

    expect(!copy.succeed(), "completion should be idempotent after the first result");
    expect(copy.result() == first_result,
           "a completed ticket should preserve the same immutable payload");
}

void completion_ticket_waits_without_consuming_the_result() {
    WindowTicket ticket;

    expect(!ticket.wait_until(WindowTicket::Clock::now() + 1ms),
           "an incomplete ticket should report a missed deadline");
    expect(!ticket.is_ready(),
           "a ticket timeout should not manufacture a completion");

    auto copy = ticket;
    std::thread acknowledgement([copy]() mutable {
        std::this_thread::sleep_for(10ms);
        copy.cancel("registration superseded");
    });
    const bool completed =
        ticket.wait_until(WindowTicket::Clock::now() + 1s);
    acknowledgement.join();

    expect(completed, "ticket wait should wake for a delayed completion");
    expect_result(ticket.result(),
                  WindowResult::Status::Cancelled,
                  "registration superseded",
                  "deadline wait should not consume the immutable result");
}

void close_waits_for_all_participants() {
    Corona::WindowClose request;
    expect(request.complete(), "a window without subscribers may close immediately");
    const auto first = request.participate();
    const auto second = request.participate();
    expect(!request.complete(), "close completed before either participant");
    second.succeed();
    expect(!request.complete(), "close ignored an outstanding participant");
    first.succeed();
    expect(request.complete(), "independent participants did not complete");
    for (const auto status : {WindowResult::Status::Failed, WindowResult::Status::Cancelled}) {
        Corona::WindowClose failed;
        failed.participate().try_complete(status);
        expect(!failed.complete(), "failure cannot authorize native destruction");
    }
}

void queued_sources_do_not_claim_a_reader() {
    Corona::CpuFrameMailbox mailbox({1, 1});
    Corona::LayerBindingChanged event{{7, 1}, Corona::LayerId::First, 1, mailbox.source()};
    auto copy = event;
    expect(copy.source.same_source(event.source) && mailbox.acquire_reader(),
           "control events must not claim or move a reader");
}

void submissions_racing_the_final_drain_are_settled() {
    using Status = WindowResult::Status;
    auto& channel = Corona::PresentationEvents::instance();
    channel.open();
    Corona::PresentationOpened registration{};
    const auto registered = registration.registration_ticket.emplace();
    expect(channel.submit(std::move(registration)), "cannot register before start");

    Corona::CpuFrameMailbox mailbox({1, 1});
    Corona::LayerBindingChanged bind{};
    bind.source = mailbox.source();
    const auto first = bind.first_present_ticket.emplace();
    expect(channel.submit(std::move(bind)), "cannot queue first paint");

    std::array<WindowTicket, 64> removals{};
    std::thread host([&] {
        for (const auto& ticket : removals) {
            Corona::PresentationClosed remove{};
            remove.removal_ticket = ticket;
            expect(channel.submit(std::move(remove)), "lost concurrent removal");
        }
    });
    channel.close();
    host.join();
    for (const auto& ticket : removals)
        expect(ticket.is_ready() && ticket.result()->status == Status::Succeeded, "unsettled removal");
    expect(registered.is_ready() && registered.result()->status == Status::Cancelled, "unsettled registration");
    expect(first.is_ready() && first.result()->status == Status::Cancelled, "unsettled first paint");
    expect(mailbox.acquire_reader() && channel.drain().empty(), "leaked final command or reader");

    Corona::PresentationOpened late{};
    const auto rejected = late.registration_ticket.emplace();
    expect(!channel.submit(std::move(late)) && rejected.is_ready(), "accepted a late registration");
    Corona::PresentationClosed removed{};
    const auto done = removed.removal_ticket;
    expect(channel.submit(std::move(removed)) && done.is_ready(), "late removal blocked");
}

}  // namespace

int main() {
    completion_ticket_is_copyable_thread_safe_and_idempotent();
    completion_ticket_waits_without_consuming_the_result();
    close_waits_for_all_participants();
    queued_sources_do_not_claim_a_reader();
    submissions_racing_the_final_drain_are_settled();
}
