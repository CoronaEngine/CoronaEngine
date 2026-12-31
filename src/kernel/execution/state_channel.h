#pragma once

#include <concurrency/dispatch/queue.h>
#include <kernel/command/snapshot_channel.h>
#include <kernel/execution/state_query.h>
#include <kernel/execution/read_scope.h>
#include <concurrency/dispatch/progress.h>

#include <limits>

#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace Corona::Kernel::State {

// Single owner, multiple readers and producers. A submitted property patch moves
// from pending to applying to published without disappearing between stages.
// Snapshot::rows contains value records keyed by their nonzero handle.
template <typename Snapshot, typename Command, typename Key>
class Channel {
   public:
    using Batch = StateBatch<Snapshot, Command>;
    using Buffer = Dispatch::Queue<Command, Key, Dispatch::CoalescePolicy::LatestWins>;
    using Row = typename StateQuery<Snapshot>::Row;

    std::uint64_t write(Command command) {
        std::unique_lock lock(transition_);
        pending_.push(std::move(command));
        return progress_.submit();
    }

    void clear_pending() {
        std::unique_lock lock(transition_);
        pending_.clear();
    }

    [[nodiscard]] Dispatch::ExecutionProgress progress() const {
        std::shared_lock lock(transition_);
        return progress_;
    }

    [[nodiscard]] const Buffer& pending() const { return pending_; }
    [[nodiscard]] const SnapshotChannel<Snapshot>& snapshots() const { return snapshots_; }

    [[nodiscard]] bool idle() const {
        std::shared_lock lock(transition_);
        return applying_.empty() && pending_.empty();
    }

    // Owner only. The immutable span stays valid until publish(). An empty
    // batch needs no publication if the system skips rebuilding idle snapshots.
    [[nodiscard]] std::span<const Command> begin_apply() {
        std::unique_lock lock(transition_);
        if (!applying_.empty()) {
            throw std::logic_error("previous state batch is still awaiting publication");
        }
        pending_.drain_into(applying_);
        progress_.begin_apply();
        return applying_;
    }

    // Call after writing the devices, before building a potentially large snapshot.
    void finish_apply() {
        std::unique_lock lock(transition_);
        progress_.finish_apply();
    }

    void publish(Snapshot snapshot) {
        std::unique_lock lock(transition_);
        snapshots_.publish(std::move(snapshot));
        progress_.finish_apply();
        progress_.publish();
        applying_.clear();
    }

    // Keep the returned lock until the other participating sources have
    // captured their inputs. Never keep it for the duration of a projection.
    [[nodiscard]] std::shared_lock<std::shared_mutex> pin(ReadScope& scope) const {
        std::shared_lock lock(transition_);
        scope.pin(this, [&] {
            Batch batch(snapshots_.read());
            for (const auto& patch : applying_) batch.applying.emplace(Key::get(patch), patch);
            batch.pending = pending_.copy_latest();
            return batch;
        });
        return lock;
    }

    [[nodiscard]] std::optional<Row> published(EntityId handle) const {
        if (const auto* batch = ReadScope::find<Batch>(this)) return batch->lookup(handle);
        return StateQuery<Snapshot>::lookup(snapshots_.read(), handle);
    }

    // Capture one coherent set of inputs. Producers only take the buffer lock.
    // Search the immutable snapshot and project fields outside both locks.
    [[nodiscard]] std::optional<Row> read(EntityId handle, Row initial = {}) const {
        if (!handle) return std::nullopt;
        const auto project = [](Row& row, const Command& patch) { Key::project(row, patch); };
        if (const auto* batch = ReadScope::find<Batch>(this))
            return batch->view(handle, std::move(initial), project);
        StateQuery<Snapshot> query;
        std::optional<Command> applying;
        std::optional<Command> pending;
        {
            std::shared_lock lock(transition_);
            query.snapshot = snapshots_.read();
            for (const auto& patch : applying_) {
                if (Key::get(patch) == handle) {
                    applying.emplace(patch);
                    break;
                }
            }
            pending = pending_.peek(handle);
        }
        return std::move(query).resolve(handle, std::move(initial), project, applying, pending);
    }

   private:
    mutable std::shared_mutex transition_;
    Dispatch::ExecutionProgress progress_;
    // One patch per handle. Never silently evict an acknowledged edit.
    Buffer pending_{(std::numeric_limits<std::size_t>::max)()};
    std::vector<Command> applying_;
    SnapshotChannel<Snapshot> snapshots_;
};

}  // namespace Corona::Kernel::State
