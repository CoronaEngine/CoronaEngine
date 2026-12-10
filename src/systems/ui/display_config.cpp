#include <corona/systems/ui/display_config.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>

#include <nlohmann/json.hpp>

namespace Corona::Systems::UI {
namespace {

bool valid_side(long long value) {
    return value >= kDisplayMinSide && value <= kDisplayMaxSide;
}

bool read_env(int& width, int& height) {
    const char* raw_width = std::getenv("CORONA_DISPLAY_WIDTH");
    const char* raw_height = std::getenv("CORONA_DISPLAY_HEIGHT");
    if (raw_width == nullptr || raw_height == nullptr) return false;
    char* end = nullptr;
    const long long parsed_width = std::strtoll(raw_width, &end, 10);
    if (end == raw_width || *end != '\0' || !valid_side(parsed_width)) return false;
    const long long parsed_height = std::strtoll(raw_height, &end, 10);
    if (end == raw_height || *end != '\0' || !valid_side(parsed_height)) return false;
    width = static_cast<int>(parsed_width);
    height = static_cast<int>(parsed_height);
    return true;
}

bool read_file(int& width, int& height) {
    std::ifstream stream("CoronaEngine.json");
    if (!stream) return false;
    nlohmann::json config;
    try {
        stream >> config;
    } catch (const nlohmann::json::exception&) {
        return false;
    }
    const auto display = config.find("display");
    if (display == config.end() || !display->is_object()) return false;
    const auto file_width = display->find("width");
    const auto file_height = display->find("height");
    if (file_width == display->end() || file_height == display->end()) return false;
    if (!file_width->is_number_integer() || !file_height->is_number_integer()) return false;
    const long long parsed_width = file_width->get<long long>();
    const long long parsed_height = file_height->get<long long>();
    if (!valid_side(parsed_width) || !valid_side(parsed_height)) return false;
    width = static_cast<int>(parsed_width);
    height = static_cast<int>(parsed_height);
    return true;
}

}  // namespace

DisplaySize read_display_settings(int desktop_width, int desktop_height) {
    DisplaySize size;
    if (read_env(size.width, size.height)) {
        size.source = "env";
        return size;
    }
    if (read_file(size.width, size.height)) {
        size.source = "config";
        return size;
    }
    if (desktop_width > 0 && desktop_height > 0) {
        size.width = std::max(kDisplayMinSide, static_cast<int>(desktop_width * 0.8f));
        size.height = std::max(kDisplayMinSide, static_cast<int>(desktop_height * 0.8f));
        size.source = "desktop";
        return size;
    }
    size.width = kDisplayFallbackWidth;
    size.height = kDisplayFallbackHeight;
    size.source = "fallback";
    return size;
}

}  // namespace Corona::Systems::UI
