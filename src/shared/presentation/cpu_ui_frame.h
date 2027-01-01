#pragma once

#include <compare>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace Corona {

// A slot can be reused while snapshots of its previous generation still exist.
struct UiViewId {
    std::uint32_t slot = 0;
    std::uint64_t generation = 0;
    auto operator<=>(const UiViewId&) const = default;
    explicit operator bool() const { return generation != 0; }
};

struct CpuFrameInfo {
    UiViewId view{};
    std::uint64_t sequence = 0;
    int width = 0, height = 0;
};

// One complete, top-left-origin, tightly packed premultiplied BGRA8 image.
// The producer composites popups before publication. A lease remains valid
// across resize, view retirement and service shutdown.
struct CpuUiFrame {
    UiViewId view{};
    std::uint64_t sequence = 0;
    int width = 0, height = 0;
    std::vector<std::uint8_t> bgra;

    // External producers can lease a completed buffer without a second copy.
    std::shared_ptr<const void> lease;
    std::span<const std::uint8_t> borrowed;
    [[nodiscard]] std::span<const std::uint8_t> pixels() const {
        return lease ? borrowed : std::span<const std::uint8_t>(bgra);
    }

    [[nodiscard]] bool valid() const {
        if (!view || !sequence || width <= 0 || height <= 0) return false;
        const auto bytes = static_cast<std::uint64_t>(width) * height * 4;
        return bytes <= UINT32_MAX && pixels().size() == bytes;
    }
};

using CpuFrameRef = std::shared_ptr<const CpuUiFrame>;

}  // namespace Corona
