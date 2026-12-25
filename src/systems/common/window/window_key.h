#pragma once

#include <compare>
#include <cstdint>

namespace Corona {

// Assigned on the window owner thread before publishing any lifecycle events.
// Both SDL IDs and native handles may be recycled. Never infer a generation
// from a handle when a delayed command is consumed.
struct WindowKey {
    std::uint32_t id{};
    std::uint64_t generation{};

    auto operator<=>(const WindowKey&) const = default;
    explicit operator bool() const noexcept { return id != 0 && generation != 0; }
};

// Slots identify independent bindings, not a particular image format or producer.
enum class LayerId : std::uint8_t { First, Second };
inline constexpr unsigned layer_count = 2;

}  // namespace Corona
