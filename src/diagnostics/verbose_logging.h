#pragma once

#include <cstdlib>
#include <string_view>

namespace Corona::Diagnostics {

// Read once per process. Statistics remain available through the engine APIs
// even when we skip the periodic log snapshots.
[[nodiscard]] inline bool verbose_logging_enabled() noexcept {
    static const bool enabled = [] {
        const char* value = std::getenv("CORONA_VERBOSE_LOGS");
        return value && std::string_view(value) == "1";
    }();
    return enabled;
}

}  // namespace Corona::Diagnostics
