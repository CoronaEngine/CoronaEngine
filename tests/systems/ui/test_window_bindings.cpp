#include <systems/display/window_bindings.h>

#include <systems/common/cpu_frame_mailbox.h>
#include <stdexcept>
#include <vector>

namespace {
using namespace Corona;
using Command = LayerBindingChanged;
using Status = Display::DisplaySurfaceResult::Status;

void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

void test_binding_order(bool bind_first) {
    Systems::Detail::WindowBindings routes;
    constexpr WindowKey first{7, 10}, next{7, 11};
    int native{};
    std::vector<std::uint64_t> revisions;
    auto apply = [&](void* handle, Command command) {
        check(handle == &native, "misdirected binding");
        revisions.push_back(command.revision);
        if (command.first_present_ticket) command.first_present_ticket->succeed();
    };
    CpuFrameMailbox mailbox({1, 1});
    auto bind = [&](WindowKey key, std::uint64_t revision, LayerId slot = LayerId::Second, bool detach = false) {
        Command command{};
        if (!detach) command.source = mailbox.source();
        command.window = key;
        command.layer = slot;
        command.revision = revision;
        const auto first_present = command.first_present_ticket.emplace();
        routes.update(std::move(command), apply);
        return first_present;
    };

    if (!bind_first) routes.registered(first, &native, apply);
    auto initial = bind(first, 1);
    check(initial.is_ready() != bind_first, "binding progressed before registration");
    if (bind_first) routes.registered(first, &native, apply);
    check(initial.result() && initial.result()->status == Status::Succeeded, "missing first binding");
    check(routes.native(first) == &native && !routes.can_register(next, &native), "replaced a live window");
    check(bind(first, 2).result()->status == Status::Succeeded, "replacement failed");
    check(bind(first, 2).result()->status == Status::Cancelled, "duplicate binding");
    check(bind(first, 1, LayerId::First).result()->status == Status::Succeeded, "cross-layer coalescing");
    routes.retire(first);
    check(!routes.can_register(first, &native) && !routes.native(first), "revived retired generation");
    check(routes.can_register(next, &native), "new generation refused");
    auto pending = bind(next, 1);
    auto detach = bind(next, 3, LayerId::Second, true);
    check(pending.result() && pending.result()->status == Status::Cancelled, "obsolete first-present unsettled");
    check(bind(next, 2).result()->status == Status::Cancelled, "late binding superseded unbind");
    routes.registered(next, &native, apply);
    routes.retire(first);
    check(routes.native(next) == &native && detach.is_ready(), "late close removed replacement");
    check(bind(first, 99).result()->status == Status::Cancelled, "late command used recycled window");
    check(revisions == std::vector<std::uint64_t>{1, 2, 1, 3}, "unexpected applied revisions");
    routes.failed(&native);
    check(!routes.native(next) && !routes.can_register(next, &native), "registration failure revived");
    const WindowKey live{4, 8};
    routes.registered(live, &native, apply);
    routes.retire({4, 9}); // a rejected overlapping registration
    check(bind(live, 1).result()->status == Status::Succeeded, "future close interrupted live route");
    routes.retire(live);
    check(!routes.accepts({4, 9}), "older close rolled the generation backwards");
    auto abandoned = bind({8, 12}, 1);
    routes.retire({8, 12});
    check(abandoned.is_ready(), "close before registration leaked a ticket");
    auto shutdown = bind({9, 13}, 1);
    routes.clear();
    check(shutdown.is_ready(), "shutdown leaked a pending binding");
}
}  // namespace

int main() {
    test_binding_order(false);
    test_binding_order(true);
    auto& inbox = Corona::PresentationEvents::instance();
    inbox.open();
    for (unsigned revision = 1; revision <= 8192; ++revision) {
        Command command{};
        command.revision = revision;
        check(inbox.submit(std::move(command)), "dropped window control event");
    }
    auto batch = inbox.drain();
    check(batch.size() == 8192, "dropped control burst");
    for (unsigned i = 0; i < batch.size(); ++i) check(std::get<Command>(batch[i]).revision == i + 1, "reordered burst");
    inbox.close();
}
