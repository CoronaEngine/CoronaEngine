#pragma once

#include <systems/common/cpu_ui_frame.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace Corona::Diagnostics {

// Correlate producer and display events on one clock without logging input or pixels.
inline void trace_ui_frame(const char* stage, UiViewId view, std::uint64_t sequence = 0,
                           int width = 0, int height = 0) noexcept {
    static const bool enabled = [] {
        const char* value = std::getenv("CORONA_UI_FRAME_TRACE");
        return value && std::string_view(value) == "1";
    }();
    if (!enabled) return;
    using namespace std::chrono;
    const auto now = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
    std::fprintf(stderr, "[UiFrame] ts_ns=%lld op=%s slot=%u generation=%llu seq=%llu width=%d height=%d\n",
                 static_cast<long long>(now), stage, static_cast<unsigned>(view.slot),
                 static_cast<unsigned long long>(view.generation),
                 static_cast<unsigned long long>(sequence), width, height);
}

}  // namespace Corona::Diagnostics
