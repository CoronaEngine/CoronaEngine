#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace Corona::Systems::Vision {

// Coalesce bursts of edits without requiring moving/animated geometry to stop.
// The first dirty timestamp survives subsequent revisions; at most 250 ms of
// debounce is added before attempting the next complete geometry snapshot.
struct VisionGeometrySyncDebounce {
    using Clock = std::chrono::steady_clock;
    std::optional<Clock::time_point> first_dirty;
    std::uint32_t stable_frames{};
    // A rebuild restages the whole scene. While changes keep arriving (a bulk import adds one
    // actor per frame) any rebuild lands in the middle of a blocking structural command and eats
    // its no-progress budget. So a burst rebuilds only after a hard ceiling, not on a timer.
    static constexpr std::chrono::milliseconds kBurstCeiling{30000};

    void reset() noexcept {
        first_dirty.reset();
        stable_frames = 0;
    }

    [[nodiscard]] bool poll(bool revision_changed, Clock::time_point now) noexcept {
        if (!first_dirty) first_dirty = now;
        stable_frames = revision_changed ? 0u : stable_frames + 1u;
        if (stable_frames >= 3u) return true;                 // quiet: rebuild the settled scene
        return now - *first_dirty >= kBurstCeiling;           // burst: only the ceiling may fire
    }
};

}  // namespace Corona::Systems::Vision
