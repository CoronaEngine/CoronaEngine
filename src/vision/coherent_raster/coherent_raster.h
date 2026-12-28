#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace vision::coherent {

inline constexpr unsigned tile = 16;
inline constexpr unsigned slots = tile * tile * 3;
inline constexpr unsigned invalid_slot = ~0u;

struct Vec3 {
    float x, y, z;
};

inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

// Positive linear scale, normalized (w,x,y,z), opacity after sigmoid.
// SH follows the 3DGS real basis. Leave unused coefficients zero.
struct Gaussian {
    Vec3 position{};
    float opacity{1};
    Vec3 scale{0.01f, 0.01f, 0.01f};
    float rotation[4]{1, 0, 0, 0};
    Vec3 sh[16]{};
};

struct Panel {
    unsigned width{}, height{}, views{};
    // Period and offset in subpixels, tilt in radians.
    double period{19.1813}, tilt{0.2305}, offset{};
    bool reverse{};
    std::vector<uint8_t> indices; // optional H x W x 3, zero-based
};

struct Rig {
    Vec3 eye{0, 0, -3}, target{0, 0, 0}, up{0, -1, 0};
    float arc{53}, fov_y{45}; // degrees
    bool parallel{}; // off-axis projection through a shared focal plane
    float near_z{.15f}, far_z{1e10f}; // inference clip planes in world units
    float fx_over_fy{1};
    bool orbit_about_up{}; // keep a measured sensor axis when retargeting a real camera
};

struct Camera {
    Vec3 eye, right, down, forward;
    float fx, fy, cx, cy;
    float near_z{.15f}, far_z{1e10f};
};

std::vector<Camera> make_cameras(const Panel &panel, const Rig &rig);
std::vector<uint8_t> view_indices(const Panel &panel);
std::vector<uint8_t> load_map(const std::filesystem::path &path, const Panel &panel);
// Each valid tile entry packs (view << 16) | local RGB slot. Padding sorts last.
// When remapping, starts receives one prefix table of views+1 entries per tile.
std::vector<unsigned> make_lut(const Panel &panel, bool remap, std::vector<uint16_t> *starts = nullptr);
unsigned representative(unsigned cluster, unsigned size, unsigned views);
std::vector<Gaussian> load_ply(const std::filesystem::path &path);

struct Options {
    unsigned cluster_size{8};
    bool remap{true};
    Vec3 background{};
    unsigned batch_clusters{}; // 0 selects a batch from current free VRAM
    unsigned max_pairs{};      // 0 selects a budget automatically
};

struct Stats {
    uint64_t pairs{}, device_bytes{};
    unsigned batches{}, bands{};
    double render_ms{};
};

class Renderer {
public:
    Renderer(const std::vector<Gaussian> &cloud, const Panel &panel, Options options = {});
    ~Renderer();
    Renderer(const Renderer &) = delete;
    Renderer &operator=(const Renderer &) = delete;

    Stats render(const std::vector<Camera> &cameras, std::vector<float> *rgb);
    Stats view(const std::vector<Camera> &cameras, unsigned index, std::vector<float> *rgb);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace vision::coherent
