/**
 * @file test_command_ticket.cpp
 * @brief CommandTicket completion-slot contract.
 */

#include <kernel/command/command_ticket.h>

#include <chrono>
#include <cstdio>
#include <string>

namespace {

int g_checks = 0;
int g_failures = 0;

void check_impl(bool ok, const char* text, const char* file, int line) {
    ++g_checks;
    if (!ok) {
        std::fprintf(stderr, "  [FAIL] %s:%d: %s\n", file, line, text);
        ++g_failures;
    }
}

#define CHECK(cond) check_impl((cond), #cond, __FILE__, __LINE__)

}  // namespace

int main() {
    using namespace std::chrono_literals;
    using Corona::Kernel::CommandTicket;

    {
        CommandTicket ticket{1};
        CHECK(!ticket.ready());
        CHECK(ticket.apply([] { return std::uintptr_t{42}; }));
        CHECK(ticket.ready());
        CHECK(ticket.wait_slice(0ms));
        const auto result = ticket.result();
        CHECK(result.ok());
        CHECK(result.handle == 42);
        CHECK(result.error.empty());
    }

    {
        CommandTicket ticket{2};
        const auto abandoned = ticket.abandon("cancelled by test");
        CHECK(abandoned.handle == 0);
        CHECK(abandoned.error == "cancelled by test");
        CHECK(ticket.ready());
        CHECK(ticket.abandoned());
        CHECK(!ticket.apply([] { return std::uintptr_t{99}; }));
        CHECK(ticket.result().handle == 0);
    }

    {
        CommandTicket ticket{3};
        CHECK(ticket.apply([] { return std::uintptr_t{0}; }));
        CHECK(ticket.ready());
        CHECK(!ticket.result().ok());
        CHECK(!ticket.result().error.empty());
    }

    {
        CommandTicket ticket{4};
        CHECK(ticket.settle_failure("stopping"));
        CHECK(ticket.ready());
        CHECK(!ticket.result().ok());
        CHECK(ticket.result().error == "stopping");
        CHECK(!ticket.settle_failure("stopping again"));
        const auto same = ticket.settle_failure_result("ignored");
        CHECK(same.error == "stopping");
    }

    if (g_failures == 0) {
        std::printf("CommandTicketTests: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
