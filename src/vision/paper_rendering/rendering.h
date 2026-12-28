#pragma once

#include <Horizon.h>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace vision::papers {

using Commands = std::vector<HardwareExecutor::Command>;
using Vec3 = std::array<float, 3>;
using Vec4 = std::array<float, 4>;

struct Extent {
    uint32_t width{}, height{};
    bool operator==(const Extent&) const = default;
    [[nodiscard]] uint32_t pixels() const;
};

// Only real frames enter reconstruction. Linear RGB, alpha ignored. Guides hold
// motion in render pixels (+X right, +Y down), packed jitter and ray length
// in world units (zero for sky).
struct Frame {
    Extent size;
    HardwareBuffer color, guides;  // two contiguous float4 arrays
};

struct FramePair {
    HardwareBuffer real;
    HardwareBuffer midpoint;  // Empty when no interpolation is available.
};

struct AtmosphereParameters {
    float ground_km = 6360, top_km = 6460, rayleigh_height_km = 8, mie_height_km = 1.2f;
    Vec3 rayleigh{0.005802f, 0.013558f, 0.0331f};
    float mie = 0.003996f;
    Vec3 ozone{0.000650f, 0.001881f, 0.000085f};
    float mie_absorption = 0.000444f;
    float anisotropy = 0.8f, ground_albedo = 0.3f;
    bool operator==(const AtmosphereParameters&) const = default;
};

// Orthographic shadow projection in camera-relative km. Each row maps [x,y,z,1]
// to normalized u, v or increasing light depth. Local shadows use full marching.
struct SunShadow {
    HardwareBuffer depth;  // contiguous float array
    Extent size;
    std::array<Vec4, 3> projection{};
    float bias = 0.0002f;
};

struct SkyView {
    Vec3 sun{0.0f, 0.5f, 0.8660254f};
    Vec3 forward{0, 0, 1}, right{1, 0, 0};
    float altitude_km = 0.002f;
    float tan_half_fov_y = 0.55f;
    float projection_aspect = 0;  // 0 = output aspect, negative = reflected X
    float illuminance = 1;
    float aerial_km = 32, km_per_unit = 0.001f;
    uint32_t march_steps = 64;
    Vec3 solar_irradiance{};
};

class Atmosphere {
   public:
    Atmosphere();
    ~Atmosphere();
    // Omit surface to bake a panorama without the directional sun. The output must not alias the input.
    void record(Commands&, const AtmosphereParameters&, const SkyView&, Extent, const HardwareBuffer& output,
                const Frame* surface = nullptr, const SunShadow* shadow = nullptr);

   private:
    struct State;
    std::unique_ptr<State> state_;
};

class MobFGSR {
   public:
    MobFGSR();
    ~MobFGSR();
    // Retain two real frames. Rebuild history on a camera cut or size change.
    [[nodiscard]] HardwareBuffer push(Commands&, const Frame&, Extent output, bool cut);
    void interpolate(Commands&, const HardwareBuffer& output);
    [[nodiscard]] bool ready() const;

   private:
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace vision::papers
