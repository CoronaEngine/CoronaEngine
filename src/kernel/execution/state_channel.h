#pragma once

#include <kernel/command/command_buffer.h>
#include <kernel/command/snapshot_channel.h>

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
    using Row = typename decltype(Snapshot::rows)::value_type;

    void push(Command command) { pending_.push(std::move(command)); }
    void clear_pending() { pending_.clear(); }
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
        return applying_;
    }

    void publish(Snapshot snapshot) {
        std::unique_lock lock(transition_);
        snapshots_.publish(std::move(snapshot));
        applying_.clear();
    }

    [[nodiscard]] std::optional<Row> row(EntityId handle) const {
        return lookup(snapshots_.read(), handle);
    }

    // Capture one coherent set of inputs. Producers only take the buffer lock.
    // Search the immutable snapshot and project fields outside both locks.
    [[nodiscard]] std::optional<Row> view(EntityId handle, Row initial = {}) const {
        if (!handle) return std::nullopt;
        std::shared_ptr<const Snapshot> snapshot;
        std::optional<Command> applying;
        std::optional<Command> pending;
        {
            std::shared_lock lock(transition_);
            snapshot = snapshots_.read();
            for (const auto& patch : applying_) {
                if (Key::get(patch) == handle) {
                    applying.emplace(patch);
                    break;
                }
            }
            pending = pending_.peek(handle);
        }
        auto result = lookup(snapshot, handle);
        if (!applying && !pending) return result;
        if (!result) {
            initial.handle = handle;
            result.emplace(std::move(initial));
        }
        if (applying) Key::project(*result, *applying);
        if (pending) Key::project(*result, *pending);
        return result;
    }

   private:
    static std::optional<Row> lookup(const std::shared_ptr<const Snapshot>& snapshot,
                                     EntityId handle) {
        if (snapshot && handle) {
            for (const auto& row : snapshot->rows) {
                if (row.handle == handle) return row;
            }
        }
        return std::nullopt;
    }

    mutable std::shared_mutex transition_;
    Buffer pending_;
    std::vector<Command> applying_;
    SnapshotChannel<Snapshot> snapshots_;
};

}  // namespace Corona::Kernel
