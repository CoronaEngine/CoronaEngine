#pragma once

#include <cstdlib>
#include <string_view>

namespace vision::papers {

// Read once, before frame-buffer kernels are compiled. The unconfigured engine
// allocates no guide, history or LUT storage and keeps its original sky.
struct Settings {
    bool atmosphere{}, mobile{}, single_scattering{};
    bool mob{}, upscale{}, interpolate{}, extrapolate{}, literal_eq2{};
    bool operator==(const Settings&) const = default;

    [[nodiscard]] bool enabled() const { return atmosphere || mob; }
    [[nodiscard]] bool predicts() const { return interpolate || extrapolate; }
    [[nodiscard]] unsigned render_divisor(unsigned width, unsigned height) const {
        // Native fallback for odd viewports preserves overlay and screenshot alignment.
        return upscale && width >= 2 && height >= 2 && ((width|height)&1u)==0 ? 2u : 1u;
    }
};

inline Settings parse_settings(std::string_view sky, std::string_view mob, std::string_view eq2) {
    Settings s;
    s.mobile = sky=="mobile";
    s.single_scattering = sky=="single";
    s.atmosphere = s.mobile || s.single_scattering || sky=="1" || sky=="pc";
    s.interpolate = mob=="i" || mob=="isr";
    s.extrapolate = mob=="e" || mob=="esr";
    s.upscale = mob=="sr" || mob=="isr" || mob=="esr";
    s.mob = s.upscale || s.predicts();
    s.literal_eq2 = eq2=="literal";
    return s;
}

inline const Settings& settings() {
    auto value = [](const char* key) -> std::string_view {
        const char* v = std::getenv(key);
        return v ? v : "";
    };
    static const Settings options = parse_settings(value("CORONA_HILLAIRE"),value("CORONA_MOB_FGSR"),
                                                   value("CORONA_MOB_EQ2"));
    return options;
}
inline constexpr char guide_name[] = "Vision paper rendering: motion, jitter, distance";
} // namespace vision::papers
