/**
 * @file test_snapshot_channel.cpp
 * @brief SnapshotChannel 与 ThreadAffinity 契约测试
 *
 * 覆盖：
 * - 发布前读为空；发布后读到值与 revision
 * - revision 单调递增
 * - 旧快照在发布新快照后仍然有效（读者持有的副本不被回收）
 * - 并发读：不撕裂、revision 单调、payload 内部自洽
 * - ThreadAffinity：本线程=拥有者、异线程被识别、未绑定时不误报
 */

#include <kernel/command/snapshot_channel.h>
#include <kernel/command/thread_affinity.h>
#include <kernel/execution/state_channel.h>

#include <atomic>
#include <chrono>
#include <future>
#include <cstdio>
#include <cstdint>
#include <thread>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check_impl(bool ok, const char* text, const char* file, int line) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "  [FAIL] %s:%d: %s\n", file, line, text);
    }
}

#define CHECK(cond) check_impl((cond), #cond, __FILE__, __LINE__)

/// 快照载荷：a + b 恒等于 1000，用来检测"半更新"（撕裂读）
struct CameraRow {
    std::uintptr_t handle{0};
    int a{0};
    int b{1000};
};

struct CameraSnapshot {
    std::uint64_t tick{0};
    std::vector<CameraRow> rows;
};

struct CameraKey {
    static EntityId get(const CameraRow& row) { return row.handle; }
    static void project(CameraRow& target, const CameraRow& patch) { target = patch; }
};

void test_progress_signal() {
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    Corona::Dispatch::ProgressSignal signal;
    std::atomic<int> progress{0};
    std::promise<void> entered;
    auto waiter = std::async(std::launch::async, [&] {
        bool first = true;
        return signal.wait_until(Clock::now() + 2s, [&] {
            if (first) {
                first = false;
                entered.set_value();
            }
            return progress.load() >= 2;
        });
    });
    entered.get_future().wait();
    progress = 1;
    signal.notify();
    CHECK(waiter.wait_for(5ms) == std::future_status::timeout);
    progress = 2;
    signal.notify();
    CHECK(waiter.wait_for(500ms) == std::future_status::ready);
    CHECK(waiter.get());
    CHECK(signal.wait_until(Clock::now(), [&] { return progress == 2; }));
    CHECK(!signal.wait_until(Clock::now() + 1ms, [] { return false; }));
}

void test_publication_cutoff() {
    Corona::Kernel::State::Channel<CameraSnapshot, CameraRow, CameraKey> channel;
    const auto first = channel.write({1, 1, 999});
    const auto second = channel.write({1, 2, 998});
    CHECK(second == first + 1);
    const auto batch = channel.begin_apply();
    CHECK(batch.size() == 1 && channel.progress().applied() == 0);
    const auto later = channel.write({1, 3, 997});
    channel.finish_apply();
    const auto applied = channel.progress();
    CHECK(applied.submitted() == later && applied.applied() == second);
    CHECK(applied.published() == 0);
    channel.publish({1, {batch.front()}});
    CHECK(channel.progress().published() == second && !channel.idle());
    CHECK(channel.published(1)->a == 2 && channel.read(1)->a == 3);
    const auto next = channel.begin_apply();
    channel.publish({2, {next.front()}});
    CHECK(channel.progress().published() == later && channel.idle());
}

void test_scoped_read_survives_publication() {
    using namespace Corona::Kernel::State;
    Channel<CameraSnapshot, CameraRow, CameraKey> channel;
    channel.publish({1, {{1, 1, 999}}});
    channel.write({1, 2, 998});
    channel.write({2, 4, 996});
    (void)channel.begin_apply();
    channel.write({1, 3, 997});
    {
        ReadScope outer;
        { auto lock = channel.pin(outer); }
        // Publish and enqueue before the first lookup. A lazily cached live
        // getter would see the replacement here.
        channel.publish({2, {{1, 2, 998}, {2, 4, 996}}});
        channel.write({1, 5, 995});
        channel.write({3, 6, 994});
        CHECK(channel.published(1)->a == 1);
        CHECK(channel.read(1)->a == 3);
        CHECK(!channel.published(2) && channel.read(2)->a == 4);
        CHECK(!channel.read(3));
        {
            ReadScope nested;
            { auto lock = channel.pin(nested); }
            CHECK(channel.published(1)->a == 2 && channel.read(1)->a == 5);
            CHECK(channel.read(3)->a == 6);
        }
        CHECK(channel.read(1)->a == 3 && outer.valid());
    }
    CHECK(channel.read(1)->a == 5 && channel.pending().size() == 2);
}

void test_state_handoff() {
    Corona::Kernel::State::Channel<CameraSnapshot, CameraRow, CameraKey> channel;
    channel.write({1, 1, 999});
    CHECK(!channel.idle() && !channel.published(1));
    const auto batch = channel.begin_apply();
    CHECK(batch.size() == 1 && !channel.idle());
    CHECK(!channel.read(0) && !channel.read(2));
    const auto first = channel.read(1);
    CHECK(first && first->a == 1 && !channel.published(1));
    bool rejected = false;
    try {
        (void)channel.begin_apply();
    } catch (const std::logic_error&) {
        rejected = true;
    }
    CHECK(rejected);
    channel.publish({1, {{1, 1, 999}}});
    CHECK(channel.idle());

    // A reader may skip revisions, but must never regress when a patch leaves
    // the queue or observe a snapshot mixed with an older applying batch.
    std::atomic<bool> started{false}, done{false};
    bool consistent = true;
    std::thread reader([&] {
        int last = 1;
        do {
            auto view = channel.read(1);
            if (!view || view->a < last || view->a + view->b != 1000) consistent = false;
            if (view) last = view->a;
            started = true;
        } while (!done);
    });
    while (!started) std::this_thread::yield();
    for (int i = 2; i <= 2000; ++i) {
        channel.write({1, i, 1000 - i});
        const auto applying = channel.begin_apply();
        channel.publish({static_cast<std::uint64_t>(i), {applying.front()}});
    }
    done = true;
    reader.join();
    CHECK(consistent);
    const auto final = channel.published(1);
    CHECK(final && final->a == 2000);
}

void test_read_before_publish() {
    Corona::Kernel::State::SnapshotChannel<CameraSnapshot> channel;
    CHECK(!channel.published());
    CHECK(channel.read() == nullptr);
    CHECK(channel.revision() == 0);
}

void test_publish_and_revision() {
    Corona::Kernel::State::SnapshotChannel<CameraSnapshot> channel;

    CameraSnapshot first;
    first.tick = 1;
    first.rows.push_back({7, 100, 900});
    CHECK(channel.publish(first) == 1);
    CHECK(channel.revision() == 1);

    auto read_back = channel.read();
    CHECK(read_back != nullptr);
    CHECK(read_back->tick == 1);
    CHECK(read_back->rows.size() == 1);
    CHECK(read_back->rows[0].handle == 7);

    CameraSnapshot second;
    second.tick = 2;
    CHECK(channel.publish(second) == 2);

    std::uint64_t revision = 0;
    auto with_revision = channel.read(&revision);
    CHECK(revision == 2);
    CHECK(with_revision->tick == 2);
    CHECK(with_revision->rows.empty());

    channel.clear();
    CHECK(!channel.published());
    CHECK(channel.revision() == 0);
}

void test_old_snapshot_survives() {
    Corona::Kernel::State::SnapshotChannel<CameraSnapshot> channel;

    CameraSnapshot first;
    first.tick = 1;
    first.rows.push_back({1, 500, 500});
    channel.publish(first);

    // 读者先拿到一份
    auto held = channel.read();
    CHECK(held != nullptr);

    // 发布者随后连续覆盖
    for (int i = 2; i <= 5; ++i) {
        CameraSnapshot next;
        next.tick = static_cast<std::uint64_t>(i);
        channel.publish(next);
    }

    // 手里这份必须还是 tick=1 且内容完整（生命周期与 DAG 解耦）
    CHECK(held->tick == 1);
    CHECK(held->rows.size() == 1);
    CHECK(held->rows[0].a == 500);
    CHECK(channel.revision() == 5);
}

void test_concurrent_readers_see_consistent_payload() {
    Corona::Kernel::State::SnapshotChannel<CameraSnapshot> channel;
    std::atomic<bool> stop{false};
    std::atomic<int> tornado_reads{0};
    std::atomic<int> failures{0};

    // 发布者：每轮 a 递增，b 恒为 1000-a，保证 a+b==1000
    std::thread publisher([&channel, &stop]() {
        for (int i = 0; i < 2000 && !stop.load(); ++i) {
            CameraSnapshot snapshot;
            snapshot.tick = static_cast<std::uint64_t>(i);
            snapshot.rows.push_back({1, i, 1000 - i});
            channel.publish(snapshot);
        }
        stop.store(true);
    });

    std::vector<std::thread> readers;
    for (int r = 0; r < 3; ++r) {
        readers.emplace_back([&channel, &stop, &tornado_reads, &failures]() {
            std::uint64_t last_revision = 0;
            while (!stop.load()) {
                std::uint64_t revision = 0;
                auto snapshot = channel.read(&revision);
                if (snapshot == nullptr) {
                    continue;
                }
                if (revision < last_revision) {
                    ++failures;  // revision 不允许回退
                }
                last_revision = revision;
                if (!snapshot->rows.empty()) {
                    const auto& row = snapshot->rows[0];
                    if (row.a + row.b != 1000) {
                        ++failures;  // 撕裂读
                    }
                }
                ++tornado_reads;
            }
        });
    }

    publisher.join();
    stop.store(true);
    for (auto& reader : readers) {
        reader.join();
    }

    CHECK(failures.load() == 0);
    CHECK(tornado_reads.load() > 0);
    CHECK(channel.revision() == 2000);
}

void test_thread_affinity() {
    Corona::Kernel::ThreadAffinity affinity;
    CHECK(!affinity.bound());
    CHECK(affinity.assert_owner_thread("unbound"));  // 未绑定时不误报

    affinity.bind_to_current_thread();
    CHECK(affinity.bound());
    CHECK(affinity.is_owner_thread());
    CHECK(affinity.assert_owner_thread("owner"));

    bool foreign_is_owner = true;
    bool foreign_assert = true;
    std::thread foreign([&affinity, &foreign_is_owner, &foreign_assert]() {
        foreign_is_owner = affinity.is_owner_thread();
        foreign_assert = affinity.assert_owner_thread("foreign");
    });
    foreign.join();

    CHECK(!foreign_is_owner);
    CHECK(!foreign_assert);
    CHECK(affinity.violations() == 1);
    CHECK(affinity.assert_owner_thread("owner again"));

    affinity.reset();
    CHECK(!affinity.bound());
    CHECK(affinity.violations() == 0);
}

}  // namespace

int main() {
    std::printf("== SnapshotChannel / ThreadAffinity tests ==\n");
    test_progress_signal();
    test_publication_cutoff();
    test_scoped_read_survives_publication();
    test_state_handoff();
    test_read_before_publish();
    test_publish_and_revision();
    test_old_snapshot_survives();
    test_concurrent_readers_see_consistent_payload();
    test_thread_affinity();

    if (g_failures == 0) {
        std::printf("OK: %d checks passed\n", g_checks);
        return 0;
    }
    std::printf("FAILED: %d of %d checks failed\n", g_failures, g_checks);
    return 1;
}
