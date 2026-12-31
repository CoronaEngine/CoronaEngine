/**
 * @file test_command_buffer.cpp
 * @brief CommandBuffer（入站命令队列）契约测试
 *
 * 覆盖：
 * - Fifo：顺序、容量拒绝、出队清空、统计
 * - LatestWins：按 key 合并、按 sequence 出队、满容量挤掉最旧 key
 * - peek：待提交视图（读己之写）与 drain 后失效
 * - erase：槽位销毁时丢弃待处理命令
 * - 多生产者：并发 push 不丢、不重、顺序可复现
 */

#include <concurrency/dispatch.h>
#include <kernel/state.h>
#include <future>
#include <functional>

#include <memory>
#include <stdexcept>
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

struct Move {
    std::uintptr_t handle{0};
    int value{0};
};

struct MoveKey {
    static std::uintptr_t get(const Move& move) noexcept { return move.handle; }
};

using FifoMoves = Corona::Dispatch::Queue<Move, MoveKey,
                                                Corona::Dispatch::CoalescePolicy::Fifo>;
using LatestMoves = Corona::Dispatch::Queue<Move, MoveKey,
                                                  Corona::Dispatch::CoalescePolicy::LatestWins>;

struct PropertyPatch {
    std::uintptr_t handle{};
    unsigned fields{};
    int mass{}, damping{};
};
struct PropertyPatchKey {
    static std::uintptr_t get(const PropertyPatch& patch) { return patch.handle; }
    static void merge(PropertyPatch& pending, const PropertyPatch& next) {
        if (next.fields & 1) pending.mass = next.mass;
        if (next.fields & 2) pending.damping = next.damping;
        pending.fields |= next.fields;
    }
};

void test_partial_properties_coalesce_without_erasing_other_fields() {
    Corona::Dispatch::Queue<PropertyPatch, PropertyPatchKey,
        Corona::Dispatch::CoalescePolicy::LatestWins> buffer;
    buffer.push({7, 1, 20, 0});
    buffer.push({7, 2, 0, 5});
    buffer.push({9, 1, 30, 0});
    buffer.push({7, 1, 40, 0});
    const auto pending = buffer.peek(7);
    CHECK(pending && pending->fields == 3 && pending->mass == 40 && pending->damping == 5);
    const auto drained = buffer.drain();
    CHECK(drained.size() == 2);
    CHECK(drained[0].handle == 9 && drained[0].mass == 30);
    CHECK(drained[1].handle == 7 && drained[1].fields == 3 && drained[1].mass == 40 && drained[1].damping == 5);
    CHECK(!buffer.peek(7));
    CHECK(buffer.stats().coalesced == 2);
}

void test_fifo_preserves_order() {
    FifoMoves buffer;
    for (int i = 0; i < 8; ++i) {
        CHECK(buffer.push(Move{static_cast<std::uintptr_t>(i % 3), i}));
    }
    CHECK(buffer.size() == 8);

    const auto drained = buffer.drain();
    CHECK(drained.size() == 8);
    for (int i = 0; i < 8; ++i) {
        CHECK(drained[static_cast<std::size_t>(i)].value == i);
    }
    CHECK(buffer.empty());
}

void test_fifo_rejects_when_full() {
    FifoMoves buffer{4};
    CHECK(buffer.push(Move{1, 0}));
    CHECK(buffer.push(Move{1, 1}));
    CHECK(buffer.push(Move{1, 2}));
    CHECK(buffer.push(Move{1, 3}));
    CHECK(!buffer.push(Move{1, 4}));  // 队列满 → 拒绝
    CHECK(buffer.size() == 4);

    const auto stats = buffer.stats();
    CHECK(stats.pushed == 4);
    CHECK(stats.dropped == 1);

    const auto drained = buffer.drain();
    CHECK(drained.size() == 4);
    CHECK(drained.back().value == 3);  // 被拒绝的那条没有混进来
    CHECK(buffer.stats().drained == 4);
}

void test_latest_wins_coalesces_per_key() {
    LatestMoves buffer;
    buffer.push(Move{7, 1});
    buffer.push(Move{9, 1});
    buffer.push(Move{7, 2});
    buffer.push(Move{7, 3});

    CHECK(buffer.size() == 2);  // 两个 key
    const auto stats = buffer.stats();
    CHECK(stats.pushed == 4);
    CHECK(stats.coalesced == 2);  // 7 被覆盖两次

    const auto drained = buffer.drain();
    CHECK(drained.size() == 2);
    // 按 sequence 排序：7 的最新一条（3）在 9（1）之后
    CHECK(drained[0].handle == 9);
    CHECK(drained[0].value == 1);
    CHECK(drained[1].handle == 7);
    CHECK(drained[1].value == 3);
}

void test_latest_wins_orders_by_sequence() {
    LatestMoves buffer;
    buffer.push(Move{1, 100});
    buffer.push(Move{2, 200});
    buffer.push(Move{1, 101});  // 覆盖 key=1，sequence 更新到末尾

    const auto drained = buffer.drain();
    CHECK(drained.size() == 2);
    CHECK(drained[0].handle == 2);
    CHECK(drained[1].handle == 1);
    CHECK(drained[1].value == 101);
}

void test_latest_wins_evicts_oldest_key_at_capacity() {
    LatestMoves buffer{2};
    buffer.push(Move{1, 1});
    buffer.push(Move{2, 2});
    buffer.push(Move{3, 3});  // 满 → 挤掉最旧的 key=1

    const auto drained = buffer.drain();
    CHECK(drained.size() == 2);
    CHECK(drained[0].handle == 2);
    CHECK(drained[1].handle == 3);
    CHECK(buffer.stats().dropped == 1);
}

void test_peek_is_pending_view() {
    LatestMoves buffer;
    CHECK(!buffer.peek(5).has_value());

    buffer.push(Move{5, 41});
    const auto pending = buffer.peek(5);
    CHECK(pending.has_value());
    CHECK(pending->value == 41);

    buffer.push(Move{5, 42});  // 读己之写：pending 立刻反映最新提交
    CHECK(buffer.peek(5)->value == 42);

    (void)buffer.drain();
    CHECK(!buffer.peek(5).has_value());

    FifoMoves fifo;
    fifo.push(Move{3, 7});
    fifo.push(Move{4, 8});
    CHECK(fifo.peek(4).has_value());
    CHECK(fifo.peek(4)->value == 8);
    CHECK(!fifo.peek(9).has_value());
}

void test_erase_drops_pending_for_key() {
    LatestMoves latest;
    latest.push(Move{1, 1});
    latest.push(Move{2, 2});
    CHECK(latest.erase(1));
    CHECK(latest.size() == 1);
    CHECK(!latest.peek(1).has_value());

    FifoMoves fifo;
    fifo.push(Move{1, 1});
    fifo.push(Move{2, 2});
    fifo.push(Move{1, 3});
    CHECK(fifo.erase(1));
    CHECK(fifo.size() == 1);
    CHECK(fifo.drain()[0].handle == 2);
}

void test_multithreaded_producers_fifo() {
    constexpr int kThreads = 4;
    constexpr int kPerThread = 500;
    FifoMoves buffer{kThreads * kPerThread};

    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&buffer, t]() {
            for (int i = 0; i < kPerThread; ++i) {
                buffer.push(Move{static_cast<std::uintptr_t>(t), i});
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }

    const auto drained = buffer.drain();
    CHECK(drained.size() == static_cast<std::size_t>(kThreads * kPerThread));
    CHECK(buffer.stats().dropped == 0);

    // 每个线程内部的相对顺序必须保持（跨线程的绝对顺序不做承诺）
    std::vector<int> next(kThreads, 0);
    bool order_ok = true;
    for (const auto& move : drained) {
        const auto thread = static_cast<std::size_t>(move.handle);
        if (move.value != next[thread]) {
            order_ok = false;
            break;
        }
        ++next[thread];
    }
    CHECK(order_ok);
}

void test_multithreaded_producers_latest_wins() {
    constexpr int kThreads = 4;
    constexpr int kPerThread = 400;
    LatestMoves buffer;

    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&buffer, t]() {
            for (int i = 0; i < kPerThread; ++i) {
                buffer.push(Move{static_cast<std::uintptr_t>(t), i});
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }

    CHECK(buffer.size() == static_cast<std::size_t>(kThreads));  // 每个线程一个 key
    const auto drained = buffer.drain();
    CHECK(drained.size() == static_cast<std::size_t>(kThreads));

    // 每个 key 的最终值必须是该线程最后提交的那条
    std::vector<bool> seen(kThreads, false);
    for (const auto& move : drained) {
        const auto thread = static_cast<std::size_t>(move.handle);
        CHECK(move.value == kPerThread - 1);
        seen[thread] = true;
    }
    CHECK(seen[0] && seen[1] && seen[2] && seen[3]);

    const auto stats = buffer.stats();
    CHECK(stats.pushed == static_cast<std::uint64_t>(kThreads * kPerThread));
    CHECK(stats.coalesced == static_cast<std::uint64_t>(kThreads * (kPerThread - 1)));
    CHECK(stats.dropped == 0);
}

void test_fifo_batch() {
    Corona::Dispatch::Queue<std::unique_ptr<int>> queue(2);
    CHECK(queue.push(std::make_unique<int>(1)));
    std::unique_ptr<int> batch[]{std::make_unique<int>(2), std::make_unique<int>(3)};
    CHECK(!queue.push_batch(batch));
    CHECK(batch[0] && batch[1]);
    CHECK(queue.stats().dropped == 2 && queue.size() == 1);
    CHECK(*queue.drain().front() == 1);
    CHECK(queue.stats().applied == 0);
    queue.acknowledge(1);
    CHECK(queue.push_batch(batch));
    CHECK(!batch[0] && !batch[1]);
    auto all = queue.drain();
    CHECK(all.size() == 2 && *all[0] == 2 && *all[1] == 3);
    CHECK(queue.stats().pushed == 3 && queue.stats().drained == 3);
    CHECK(queue.stats().applied == 1);
    queue.acknowledge(2);
    CHECK(queue.stats().applied == queue.stats().pushed);
}

void test_task_completion() {
    using namespace std::chrono_literals;
    using Corona::Dispatch::TaskCompletion;
    TaskCompletion<std::unique_ptr<int>> task(1);
    CHECK(!task.wait_for(0ms));
    std::thread owner([&] { task.apply([] { return std::make_unique<int>(42); }); });
    CHECK(task.wait_for(5s));
    owner.join();
    CHECK(!task.abandon("late"));
    auto result = task.take_result();
    CHECK(result.ok() && **result.value == 42);

    TaskCompletion<int> cancelled(2);
    CHECK(cancelled.abandon("timeout"));
    CHECK(!cancelled.settle_failure("stop"));
    bool ran = false;
    CHECK(!cancelled.apply([&] { ran = true; return 3; }));
    CHECK(!ran && cancelled.abandoned());
    CHECK(cancelled.take_result().error == "timeout");

    TaskCompletion<int> stopped(3);
    CHECK(stopped.settle_failure("stop"));
    CHECK(!stopped.abandoned() && !stopped.apply([] { return 4; }));
    CHECK(stopped.take_result().error == "stop");

    TaskCompletion<int> failed(4);
    CHECK(failed.apply([]() -> int { throw std::runtime_error("failed"); }));
    CHECK(failed.take_result().error == "failed");

    TaskCompletion<int> zero(5);
    CHECK(zero.apply([] { return 0; }));
    CHECK(zero.take_result().value == 0);
}

void test_dispatch_and_state() {
    using namespace Corona::Kernel;
    namespace Dispatch = Corona::Dispatch;
    using namespace std::chrono_literals;
    struct Request { int value; Dispatch::Reply<int> reply; };
    Dispatch::Queue<Request> queue(1);
    auto task = Dispatch::submit(queue, Request{41});
    auto rejected = Dispatch::submit(queue, Request{1});
    CHECK(rejected->wait_for(0ms) && !rejected->take_result().ok());
    CHECK(!task->wait_for(0ms));
    auto waiter = std::async(std::launch::async, [task] { return task->get(); });
    auto batch = queue.drain();
    CHECK(batch.front().reply->complete(batch.front().value + 1));
    CHECK(!task->complete(0));
    CHECK(waiter.get() == 42 && task->get() == 42);
    auto cancelled = Dispatch::submit(queue, Request{0});
    CHECK(cancelled->abandon("timeout"));
    CHECK(!queue.drain().front().reply->complete(1));
    CHECK(Dispatch::post(queue, Request{2}));
    CHECK(!queue.drain().front().reply);

    auto discarded = Dispatch::submit(queue, Request{7});
    queue.clear();
    CHECK(discarded->wait_for(0ms) && !discarded->take_result().ok());

    Dispatch::Reply<std::unique_ptr<int>> prepared;
    auto prepare = Dispatch::defer(prepared, [] { return std::make_unique<int>(17); });
    CHECK(!prepared->ready());
    prepare();
    CHECK(*prepared->take() == 17);
    Dispatch::Reply<int> skipped;
    { auto ignored = Dispatch::defer(skipped, [] { return 10; }); }
    CHECK(skipped->ready() && !skipped->take_result().ok());

    std::jthread owner;
    auto pinned = Dispatch::async(owner, [] { return std::this_thread::get_id(); });
    CHECK(pinned->get() == owner.get_id());
    owner.join();

    struct Executor {
        bool submit(int priority, std::function<void()> fn) {
            if (priority == 0) return false;
            fn();
            return true;
        }
    } executor;
    auto built = Dispatch::async(executor, 1, [] { return std::make_unique<int>(42); });
    CHECK(*built->take_result().value.value() == 42);
    auto stopped = Dispatch::async(executor, 0, [] { return 7; });
    CHECK(stopped->wait_for(0ms) && !stopped->take_result().ok());
    auto failed = Dispatch::async(executor, 1, []() -> int { throw std::runtime_error("worker"); });
    CHECK(failed->take_result().error == "worker");

    auto fallback = Dispatch::async(executor, 0, [] { return 1; }, -1);
    CHECK(fallback->get() == -1);
    bool ran = false;
    auto signal = Dispatch::async(executor, 1, [&] { ran = true; });
    CHECK(signal->wait_for(0ms) && signal->take_result().ok() && ran);

    LatestMoves latest(2);
    CHECK(latest.upsert({1, 10}) == Dispatch::Update::Inserted);
    CHECK(latest.upsert({2, 20}) == Dispatch::Update::Inserted);
    CHECK(latest.upsert({1, 11}) == Dispatch::Update::Replaced);
    CHECK(latest.upsert({3, 30}) == Dispatch::Update::Evicted);
    CHECK(!latest.peek(2) && latest.peek(1)->value == 11);
    CHECK(latest.erase(1) && latest.drain().size() == 1);

    Dispatch::Inbox<int> inbox;
    inbox.post(1);
    inbox.post(2);
    inbox.post(3, true);
    CHECK(*inbox.front() == 3 && *inbox.back() == 2);
    *inbox.back() = 4;
    CHECK(inbox.drain(2) == std::vector<int>({3, 1}));
    auto rest = inbox.take_all();
    CHECK(rest.size() == 1 && rest.front() == 4 && !inbox.front() && !inbox.back());

    struct Row { std::uintptr_t handle; int value; };
    struct Snapshot { std::vector<Row> rows; };
    struct Key {
        static auto get(const Row& r) { return r.handle; }
        static void project(Row& row, const Row& edit) { row.value = edit.value; }
    };
    State::Channel<Snapshot, Row, Key> a, b;
    a.write({1, 10});
    b.write({1, 11});
    {
        auto scope = State::read_scope(a, b);
        std::thread producer([&] { a.write({1, 20}); b.write({1, 21}); });
        producer.join();
        CHECK(a.read(1)->value == 10 && b.read(1)->value == 11);
        CHECK(!a.published(1));
    }
    CHECK(a.read(1)->value == 20 && b.read(1)->value == 21);
}

}  // namespace

int main() {
    std::printf("== CommandBuffer tests ==\n");
    test_fifo_batch();
    test_task_completion();
    test_dispatch_and_state();
    test_fifo_preserves_order();
    test_fifo_rejects_when_full();
    test_latest_wins_coalesces_per_key();
    test_partial_properties_coalesce_without_erasing_other_fields();
    test_latest_wins_orders_by_sequence();
    test_latest_wins_evicts_oldest_key_at_capacity();
    test_peek_is_pending_view();
    test_erase_drops_pending_for_key();
    test_multithreaded_producers_fifo();
    test_multithreaded_producers_latest_wins();

    if (g_failures == 0) {
        std::printf("OK: %d checks passed\n", g_checks);
        return 0;
    }
    std::printf("FAILED: %d of %d checks failed\n", g_failures, g_checks);
    return 1;
}
