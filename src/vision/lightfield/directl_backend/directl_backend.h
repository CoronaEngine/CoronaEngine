#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace corona::directl_native {

struct Config {
    // Optional absolute override for the runtime shipped beside the integrator.
    std::filesystem::path bin_dir;
    std::string scene = "lego";
    std::uint32_t width = 1536, height = 2048;
    std::string mode = "standard";
};

struct Camera {
    // World-space axes of the loaded model. right = normalize(cross(forward, up)).
    std::array<float, 3> position{}, forward{}, up{};
    float fov_y_degrees = 60.0f;
};

struct FrameStats {
    double gpu_ms{}, readback_ms{};
    std::uint64_t rays{}, gaussians{};
    std::uint32_t views{};
};

// Synchronous renderer for one model and display profile. Own from one render thread.
// CUDA/OptiX and D3D12 headers stay private to this library. No window or child process.
class Renderer {
public:
    explicit Renderer(const Config& config);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;
    [[nodiscard]] Camera default_camera() const;
    // Tightly packed, top-down RGBA8 UNORM interlaced output. Throws on backend failure.
    [[nodiscard]] FrameStats render(std::uint8_t* rgba, std::size_t bytes,
                                    const Camera* camera = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace corona::directl_native
