#pragma once

#include <services/reflection/value.h>

#include <cstdint>
#include <optional>
#include <utility>

namespace Corona::Host {

// Both script transports use signed 64-bit integers and double-precision numbers.
// Keep the original width in reflection and narrow only at the transport boundary.
inline std::optional<std::int64_t> script_integer(const Reflection::Value& value) {
    if (auto* x = value.get_if<std::int64_t>()) return *x;
    if (auto* x = value.get_if<std::int32_t>()) return *x;
    if (auto* x = value.get_if<std::uint32_t>()) return *x;
    if (auto* x = value.get_if<std::int16_t>()) return *x;
    if (auto* x = value.get_if<std::uint16_t>()) return *x;
    if (auto* x = value.get_if<std::int8_t>()) return *x;
    if (auto* x = value.get_if<std::uint8_t>()) return *x;
    if (auto* x = value.get_if<std::uint64_t>(); x && std::in_range<std::int64_t>(*x)) return *x;
    return std::nullopt;
}

inline std::optional<double> script_number(const Reflection::Value& value) {
    if (const auto* x = value.get_if<double>()) return *x;
    if (const auto* x = value.get_if<float>()) return *x;
    return std::nullopt;
}

}  // namespace Corona::Host
