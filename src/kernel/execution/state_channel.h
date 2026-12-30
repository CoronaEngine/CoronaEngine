#pragma once

#include <kernel/command/command_buffer.h>
#include <kernel/command/snapshot_channel.h>
#include <kernel/execution/state_query.h>
#include <kernel/execution/progress.h>

#include <limits>

#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace Corona::Kernel {

// Single owner, multiple readers and producers. A submitted property patch moves
// from pending to applying to published without disappearing between stages.
// Snapshot::rows contains value records keyed by their nonzero handle.
template <typename Snapshot, typename Command, typename Key>
class StateChannel {
   public:
    using Buffer = CommandBuffer<Command, Key, CoalescePolicy::LatestWins>;
    using Row = typename StateQuery<Snapshot>::Row;

    std::uint64_t push(Command command) {
        std::unique_lock lock(transition_);
        pending_.push(std::move(command));
        return progress_.submit();
    }

    void clear_pending() {
        std::unique_lock lock(transition_);
        pending_.clear();
    }

    [[nodiscard]] ExecutionProgress progress() const {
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

    [[nodiscard]] std::optional<Row> row(EntityId handle) const {
        return StateQuery<Snapshot>::lookup(snapshots_.read(), handle);
    }

    // Capture one coherent set of inputs. Producers only take the buffer lock.
    // Search the immutable snapshot and project fields outside both locks.
    [[nodiscard]] std::optional<Row> view(EntityId handle, Row initial = {}) const {
        if (!handle) return std::nullopt;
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
        return std::move(query).resolve(handle, std::move(initial),
            [](Row& row, const Command& patch) { Key::project(row, patch); }, applying, pending);
    }

   private:
    mutable std::shared_mutex transition_;
    ExecutionProgress progress_;
    // One patch per handle. Never silently evict an acknowledged edit.
    Buffer pending_{(std::numeric_limits<std::size_t>::max)()};
    std::vector<Command> applying_;
    SnapshotChannel<Snapshot> snapshots_;
};

}  // namespace Corona::Kernel
