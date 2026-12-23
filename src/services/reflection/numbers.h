#pragma once

#include <services/reflection/value.h>

#include <cstdint>
#include <optional>
#include <utility>

namespace Corona::Reflection {

// Preserve signedness for bindings that can represent all 64 bits.
inline std::optional<int64_t> signed_integer(const Value& value) {
    if (auto x = value.get_if<int64_t>()) return *x;
    if (auto x = value.get_if<int32_t>()) return *x;
    if (auto x = value.get_if<int16_t>()) return *x;
    if (auto x = value.get_if<int8_t>()) return *x;
    return {};
}

inline std::optional<uint64_t> unsigned_integer(const Value& value) {
    if (auto x = value.get_if<uint64_t>()) return *x;
    if (auto x = value.get_if<uint32_t>()) return *x;
    if (auto x = value.get_if<uint16_t>()) return *x;
    if (auto x = value.get_if<uint8_t>()) return *x;
    return {};
}

inline std::optional<int64_t> script_integer(const Value& value) {
    if (auto x = signed_integer(value)) return *x;
    if (auto x = unsigned_integer(value); x && std::in_range<int64_t>(*x)) return *x;
    return {};
}

inline std::optional<double> script_number(const Value& value) {
    if (const auto* x = value.get_if<double>()) return *x;
    if (const auto* x = value.get_if<float>()) return *x;
    return std::nullopt;
}

}  // namespace Corona::Reflection
