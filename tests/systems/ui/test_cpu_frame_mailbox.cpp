#include <systems/common/cpu_frame_mailbox.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <thread>
#include <type_traits>

namespace {
using namespace Corona;
constexpr UiViewId view{5, 123};

static_assert(!std::is_copy_constructible_v<CpuFrameReader>);
static_assert(!std::is_copy_assignable_v<CpuFrameReader>);
static_assert(std::is_nothrow_move_constructible_v<CpuFrameReader>);

void check(bool ok, const char* message) {
    if (ok) return;
    std::fprintf(stderr, "CpuFrameMailboxTests: %s\n", message);
    std::exit(1);
}

CpuFrameRef image(std::uint64_t sequence, UiViewId target = view) {
    return std::make_shared<CpuUiFrame>(
        CpuUiFrame{target, sequence, 1, 1, {static_cast<std::uint8_t>(sequence), 0, 0, 255}});
}

void exclusive_reading_and_validation() {
    CpuFrameMailbox mailbox(view);
    auto first = image(1);
    check(mailbox.publish(first), "first publication failed");
    auto reader = mailbox.acquire_reader();
    check(reader && !mailbox.acquire_reader() && !mailbox.take_unbound(), "two readers acquired the view");
    check(!mailbox.publish(image(2, {view.slot, view.generation + 1})), "wrong generation accepted");
    check(!mailbox.publish(std::make_shared<CpuUiFrame>(CpuUiFrame{view, 2, 2, 1, {1, 2, 3, 4}})),
          "wrong row length accepted");
    check(!mailbox.publish(std::make_shared<CpuUiFrame>(
              CpuUiFrame{view, 2, std::numeric_limits<int>::max(), 100, {}})), "oversized image accepted");
    auto metadata = reader.peek_latest();
    check(metadata && metadata->sequence == 1 && metadata->view == view &&
          metadata->width == 1 && metadata->height == 1, "first frame metadata lost");
    check(reader.take_latest() == first && !reader.take_latest() && !reader.peek_latest(),
          "reader copied or replayed image");
    check(first.use_count() == 1 && !mailbox.publish(first), "unrequested retention or stale submission");
    check(mailbox.publish(image(2)) && mailbox.publish(image(3)), "could not replace an unconsumed frame");
    reader.reset();
    auto unbound = mailbox.take_unbound();
    check(unbound && unbound->sequence == 3 && !mailbox.take_unbound(), "release lost the latest frame");
}

void single_slot_retirement() {
    CpuFrameMailbox mailbox(view);
    auto reader = mailbox.acquire_reader();
    auto first = image(1);
    check(mailbox.publish(first) && reader.take_latest() == first, "reader missed frame");
    check(first.use_count() == 1 && !reader.peek_latest(), "consumed frame retained");
    auto second = image(2);
    check(mailbox.publish(second), "publication failed");
    mailbox.discard_latest();
    check(second.use_count() == 1 && !reader.take_latest() && !mailbox.publish(second),
          "discard retained or replayed a stale frame");
    for (int i = 3; i <= 100; ++i)
        check(mailbox.publish(image(i)), "slow reader blocked producer");
    reader.reset();
    reader = mailbox.acquire_reader();
    auto newest = reader.take_latest();
    check(newest && newest->sequence == 100 && !reader.take_latest(), "stale backlog after rebind");
}

void lifetime_and_rebinding() {
    CpuFrameReader reader;
    CpuFrameRef held;
    CpuFrameSource source;
    {
        CpuFrameMailbox old(view), current({view.slot, view.generation + 1});
        reader = old.acquire_reader();
        source = current.frame_source();
        reader = CpuFrameReader::claim(source);
        check(!current.acquire_reader(), "source and producer acquired the same slot");
        check(bool(old.acquire_reader()), "move assignment leaked old binding");
        check(current.publish(image(1, reader.view())), "new generation rejected");
        held = reader.take_latest();
        check(held && current.publish(image(2, reader.view())), "latest publication failed");
    }
    check(!CpuFrameReader::claim(source), "closed producer allowed a new reader");
    check(reader.closed() && !reader.take_latest() && !reader.peek_latest() &&
          held->bgra[0] == 1, "producer destruction broke reader lifetime");
    reader.reset();
    check(source.expired() && !CpuFrameReader::claim(source), "expired source retained the slot");
}

void cross_thread_delivery() {
    CpuFrameMailbox mailbox(view);
    auto reader = mailbox.acquire_reader();
    constexpr std::uint64_t last = 5000;
    std::atomic<bool> done{false};
    std::jthread consumer([reader = std::move(reader), &done]() mutable {
        std::uint64_t previous = 0;
        while (previous != last) {
            const bool completed = done.load();
            auto next = reader.take_latest();
            if (!next) {
                check(!completed, "missed final frame");
                std::this_thread::yield();
                continue;
            }
            check(next->sequence > previous && next->bgra[0] == static_cast<std::uint8_t>(next->sequence),
                  "torn or unordered frame");
            previous = next->sequence;
        }
    });
    check(!reader, "moved reader remained active");
    for (std::uint64_t sequence = 1; sequence <= last; ++sequence) {
        auto next = image(sequence);
        check(mailbox.publish(next), "producer failed");
    }
    done = true;
    consumer.join();
    mailbox.close();
    check(!mailbox.publish(image(last + 1)) && !mailbox.acquire_reader(), "retired mailbox reopened");
}
}  // namespace

int main() {
    exclusive_reading_and_validation();
    single_slot_retirement();
    lifetime_and_rebinding();
    cross_thread_delivery();
}
