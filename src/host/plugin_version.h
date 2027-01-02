#pragma once

#include <array>
#include <charconv>
#include <optional>
#include <string_view>

namespace Corona::Startup {
// Numeric versions only. Missing minor/patch components are zero.
using PluginVersion = std::array<unsigned, 3>;
inline std::optional<PluginVersion> parse_plugin_version(std::string_view text) {
    PluginVersion result{};
    for (auto& part : result) {
        if (text.empty()) return {};
        const auto n = text.find('.');
        const auto field = text.substr(0, n);
        const auto end = field.data() + field.size();
        const auto [ptr, error] = std::from_chars(field.data(), end, part);
        if (error != std::errc{} || ptr != end) return {};
        if (n == text.npos) return result;
        text.remove_prefix(n + 1);
    }
    return {};
}

inline bool valid_plugin_constraint(std::string_view text) {
    if (text.starts_with(">=") || text.starts_with("<=") || text.starts_with("==")) text.remove_prefix(2);
    else if (text.starts_with('>') || text.starts_with('<') || text.starts_with('=')) text.remove_prefix(1);
    return parse_plugin_version(text).has_value();
}

inline bool matches_plugin_version(std::string_view actual, std::string_view constraint) {
    auto found = parse_plugin_version(actual);
    for (std::string_view op : {">=", "<=", "==", ">", "<", "=", ""}) {
        if (!constraint.starts_with(op)) continue;
        auto expected = parse_plugin_version(constraint.substr(op.size()));
        if (!found || !expected) return false;
        if (op == ">=") return *found >= *expected;
        if (op == "<=") return *found <= *expected;
        if (op == ">") return *found > *expected;
        if (op == "<") return *found < *expected;
        return *found == *expected;
    }
    return false;
}
}  // namespace Corona::Startup
