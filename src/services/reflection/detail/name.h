#pragma once

#include <array>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace Corona::Reflection::detail {

// C++20 has no standard spelling for a non-type template argument. Keep
// compiler-specific parsing here and reject anything except an identifier.
template <auto V>
consteval std::string_view symbol_name() {
#if defined(__clang__) || defined(__GNUC__)
    std::string_view text = __PRETTY_FUNCTION__;
    const auto start = text.find("V = ");
    if (start == text.npos) return {};
    text.remove_prefix(start + 4);
    text = text.substr(0, text.find_first_of(";]"));
#elif defined(_MSC_VER)
    std::string_view text = __FUNCSIG__;
    constexpr std::string_view marker = "symbol_name<";
    const auto start = text.find(marker);
    if (start == text.npos || !text.ends_with(">(void)")) return {};
    text.remove_prefix(start + marker.size());
    text = text.substr(0, text.rfind(">(void)"));
    // MSVC prints the whole function type, including the calling convention.
    if constexpr (!std::is_enum_v<decltype(V)>)
        text = text.substr(0, text.find('('));
#else
    std::string_view text{};
#endif
    if (text.starts_with('(')) return {};  // unnamed enum value
    text.remove_prefix(text.find_last_of(" :&") + 1);
    if (text.empty() || (text.front() >= '0' && text.front() <= '9')) return {};
    for (char c : text)
        if (!(c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9'))) return {};
    return text;
}

template <auto V>
std::string inferred_name() {
    constexpr auto name = symbol_name<V>();
    static_assert(!name.empty(), "cannot infer the symbol name; register an explicit name");
    return std::string(name);
}

// A bounded scan supports holes and negative values. Use explicit enumeration
// for aliases, flags or widely separated values.
template <class E, int First, int Last>
constexpr auto enum_names() {
    using U = std::underlying_type_t<E>;
    static_assert(First <= Last && static_cast<long long>(Last) - First < 1024);
    if constexpr (std::is_signed_v<U>)
        static_assert(First >= (std::numeric_limits<U>::lowest)() && Last <= (std::numeric_limits<U>::max)());
    else
        static_assert(First >= 0 && static_cast<unsigned>(Last) <= (std::numeric_limits<U>::max)());
    return []<size_t... I>(std::index_sequence<I...>) {
        return std::array<std::string_view, sizeof...(I)>{symbol_name<static_cast<E>(First + static_cast<int>(I))>()...};
    }(std::make_index_sequence<Last - First + 1>{});
}

}  // namespace Corona::Reflection::detail
