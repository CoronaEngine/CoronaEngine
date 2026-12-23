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
    [[nodiscard]] Extent scaled(uint32_t factor) const;
};

// Unpremultiplied linear RGB, alpha ignored. Guide layout is shared by both
// algorithms: motion in render pixels, jitter packed by pack_jitter, camera to
// hit distance in world units (0 = sky). Positive X right, positive Y down.
// Only real rendered frames may enter MobFGSR::push.
struct Frame {
    Extent size;
    HardwareBuffer color, guides;  // two contiguous float4 arrays
};
[[nodiscard]] float pack_jitter(float x, float y);

struct AtmosphereParameters {
    // Hillaire's reference implementation uses 4.440e-3 total Mie extinction
    // per km. Table 1's literal absorption is available via mie_absorption.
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
    HardwareBuffer depth; // contiguous float array
    Extent size;
    std::array<Vec4, 3> projection{};
    float bias = 0.0002f;
};

struct SkyView {
    Vec3 sun{0.0f, 0.5f, 0.8660254f};
    Vec3 forward{0, 0, 1}, right{1, 0, 0};
    float altitude_km = 0.002f;
    float tan_half_fov_y = 0.55f;
    float projection_aspect = 0; // 0 = output aspect, negative = reflected X
    float illuminance = 1;
    float aerial_km = 32, km_per_unit = 0.001f;
    uint32_t march_steps = 64;
    bool mobile = false, multiple_scattering = true, sun_disk = true;
    bool panorama = false, ray_march = false, keep_background = false;
};

struct AtmosphereTables {
    HardwareBuffer transmittance, multiple_scattering, sky_view, aerial_perspective;
    Extent sky_size;
    uint32_t slices{};
};

class Atmosphere {
public:
    Atmosphere();
    ~Atmosphere();
    // Omit surface for a sky-only render. The output must not alias the input.
    void record(Commands&, const AtmosphereParameters&, const SkyView&, Extent,
                const HardwareBuffer& output, const Frame* surface = nullptr,
                const SunShadow* shadow = nullptr);
    [[nodiscard]] const AtmosphereTables& tables() const;
    void invalidate();
private:
    struct State;
    std::unique_ptr<State> state_;
};

enum class Filter { Learned, Bilinear, Bicubic };
enum class Prediction { Interpolate, Extrapolate };
struct MobOptions {
    bool upscale = true, literal_eq2 = false;
    bool acceleration = true, refinement = true, guard_holes = true;
    float td = 0.0028f, tb = 0.13f, a = 0.34f, b = 0.81f;
    float depth_scale = 1; // D = distance / (distance + depth_scale)
    Filter filter = Filter::Learned;
    bool operator==(const MobOptions&) const = default;
};

class MobFGSR {
public:
    MobFGSR();
    ~MobFGSR();
    // Retain two I-frames. Resizing, a new option set, or a camera cut starts
    // new history. Returned buffer is valid until the next push/reset.
    [[nodiscard]] HardwareBuffer push(Commands&, const Frame&, const MobOptions&,
                                      bool cut = false, bool motion_valid = true);
    // Output must be caller-owned. Supports multiple alpha values between pushes.
    // False on the first frame: a copy of the current I-frame is emitted instead.
    bool generate(Commands&, Prediction, float alpha, const HardwareBuffer& output);
    [[nodiscard]] bool ready() const;
    [[nodiscard]] Extent output_size() const;
    [[nodiscard]] const HardwareBuffer& motion_pairs() const;
    [[nodiscard]] const HardwareBuffer& winning_sources() const;
    void reset();
private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace vision::papers
