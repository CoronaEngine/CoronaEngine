#pragma once

#include <kernel/entity_id.h>

#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>

namespace Corona::Kernel::State {

// Capture the immutable snapshot (or a complete owner preview) and patches
// under the channel transition lock. Resolve afterwards so scanning a large
// snapshot never blocks a producer. Later patches win only on fields they own.
template <typename Snapshot>
struct StateQuery {
    using Row = typename decltype(Snapshot::rows)::value_type;

    std::shared_ptr<const Snapshot> snapshot;
    std::optional<Row> preview;

    [[nodiscard]] static std::optional<Row> lookup(const std::shared_ptr<const Snapshot>& source,
                                                   EntityId handle) {
        if (source && handle) {
            for (const auto& row : source->rows) {
                if (row.handle == handle) return row;
            }
        }
        return std::nullopt;
    }

    template <typename Project, typename... Patches>
    [[nodiscard]] std::optional<Row> resolve(EntityId handle, Row initial, Project project,
                                              const Patches&... patches) && {
        if (!handle) return std::nullopt;
        auto result = preview ? std::move(preview) : lookup(snapshot, handle);
        if (!(patches || ...)) return result;
        if (!result) {
            initial.handle = handle;
            result.emplace(std::move(initial));
        }
        const auto apply = [&](const auto& patch) {
            if (patch) project(*result, *patch);
        };
        (apply(patches), ...);
        return result;
    }
};

// One immutable publication plus its overlays. Index once on first use,
// after the channel locks are released. Only the reading thread uses this index.
template<class Snapshot>
struct PublishedRows {
    using Row = typename StateQuery<Snapshot>::Row;
    std::shared_ptr<const Snapshot> snapshot;
    mutable std::optional<std::unordered_map<EntityId, const Row*>> index;

    explicit PublishedRows(std::shared_ptr<const Snapshot> source) : snapshot(std::move(source)) {}
    bool valid() const { return true; }

    std::optional<Row> lookup(EntityId handle) const {
        if (!snapshot || !handle) return std::nullopt;
        if (!index) {
            auto& rows = index.emplace();
            rows.reserve(snapshot->rows.size());
            for (const auto& row : snapshot->rows) rows.emplace(row.handle, &row);
        }
        const auto it = index->find(handle);
        if (it == index->end()) return std::nullopt;
        return *it->second;
    }
};

template<class Snapshot, class Patch>
struct StateBatch : PublishedRows<Snapshot> {
    using PublishedRows<Snapshot>::PublishedRows;
    using Row = typename PublishedRows<Snapshot>::Row;
    std::unordered_map<EntityId, Row> previews;
    std::unordered_map<EntityId, Patch> applying, pending;

    template<class Project>
    std::optional<Row> view(EntityId handle, Row initial, Project project) const {
        StateQuery<Snapshot> query;
        const auto it = previews.find(handle);
        if (it != previews.end()) query.preview = it->second;
        else query.preview = this->lookup(handle);
        const auto patch = [handle](const auto& entries) -> const Patch* {
            const auto found = entries.find(handle);
            return found == entries.end() ? nullptr : &found->second;
        };
        return std::move(query).resolve(handle, std::move(initial), project, patch(applying), patch(pending));
    }
};

}  // namespace Corona::Kernel::State
