#pragma once

#include <kernel/entity_id.h>

#include <memory>
#include <optional>
#include <utility>

namespace Corona::Kernel {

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
                                              const std::optional<Patches>&... patches) && {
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

}  // namespace Corona::Kernel
