#include "coherent_raster.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <stdexcept>

namespace vision::coherent {
namespace {

void validate(const Panel &p) {
    if (!p.width || !p.height || p.width > 16384 || p.height > 16384 ||
        !p.views || p.views > 256)
        throw std::invalid_argument("Expected width and height in 1..16384, views in 1..256");
}

Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

Vec3 unit(Vec3 v) {
    const float length = std::sqrt(dot(v, v));
    if (!(length > 1e-8f) || !std::isfinite(length))
        throw std::invalid_argument("Degenerate camera axes");
    return v * (1.f / length);
}

} // namespace

unsigned representative(unsigned cluster, unsigned size, unsigned views) {
    if (!size || !views || cluster > (views - 1) / size)
        throw std::invalid_argument("Invalid cluster");
    // Appendix B.1 pads the tail with duplicates of view N-1.
    return std::min(views - 1, cluster * size + size / 2);
}

std::vector<Camera> make_cameras(const Panel &panel, const Rig &rig) {
    validate(panel);
    if (!(rig.arc >= 0 && rig.arc < 180 && rig.fov_y > 0 && rig.fov_y < 180))
        throw std::invalid_argument("Invalid array angle or vertical FOV");
    if (!(rig.near_z > 0 && rig.far_z > rig.near_z && std::isfinite(rig.far_z)))
        throw std::invalid_argument("Invalid camera clip planes");
    if (!(rig.fx_over_fy > 0 && std::isfinite(rig.fx_over_fy)))
        throw std::invalid_argument("Invalid focal length ratio");
    constexpr float rad = 0.017453292519943295f;
    const auto center = rig.target - rig.eye;
    const float distance = std::sqrt(dot(center, center));
    const Vec3 forward = unit(center);
    const Vec3 right = unit(cross(forward, rig.up));
    const Vec3 down = cross(forward, right);
    const Vec3 axis = unit(rig.up);
    const float f = 0.5f * panel.height / std::tan(0.5f * rig.fov_y * rad);
    std::vector<Camera> cameras(panel.views);
    for (unsigned v = 0; v < panel.views; ++v) {
        const float u = panel.views == 1 ? 0 : float(v) / (panel.views - 1) - 0.5f;
        const float angle = rig.arc * u * rad;
        Camera c{rig.eye, right, down, forward, f * rig.fx_over_fy, f, 0.5f * panel.width, 0.5f * panel.height,
                 rig.near_z, rig.far_z};
        if (rig.parallel) {
            const float slope = std::tan(angle);
            c.eye = rig.eye + right * (distance * slope);
            c.cx += c.fx * slope;
        } else {
            const float ca = std::cos(angle), sa = std::sin(angle);
            if (rig.orbit_about_up) {
                // Rotate around the *input* axis before looking at the common
                // least-squares focus point, which can be off the optical axis.
                c.forward = unit(forward * ca + cross(axis, forward) * sa +
                                 axis * (dot(axis, forward) * (1 - ca)));
                c.right = unit(cross(c.forward, axis));
                c.down = cross(c.forward, c.right);
            } else {
                c.forward = forward * ca - right * sa;
                c.right = right * ca + forward * sa;
            }
            c.eye = rig.target - c.forward * distance;
        }
        cameras[v] = c;
    }
    return cameras;
}

std::vector<uint8_t> load_map(const std::filesystem::path &path, const Panel &panel) {
    validate(panel);
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const size_t size = size_t(panel.width) * panel.height * 3;
    if (!file || file.tellg() != std::streamoff(size))
        throw std::invalid_argument("Expected a raw H x W x 3 uint8 viewpoint map: " + path.string());
    file.seekg(0);
    std::vector<uint8_t> data(size);
    if (!file.read(reinterpret_cast<char *>(data.data()), std::streamsize(size)) ||
        *std::max_element(data.begin(), data.end()) >= panel.views)
        throw std::invalid_argument("Unreadable or out-of-range viewpoint map");
    return data;
}

std::vector<uint8_t> view_indices(const Panel &p) {
    validate(p);
    const auto size = size_t(p.width) * p.height * 3;
    if (!p.indices.empty()) {
        if (p.indices.size() != size || *std::max_element(p.indices.begin(), p.indices.end()) >= p.views)
            throw std::invalid_argument("Invalid H x W x 3 viewpoint map");
        return p.indices;
    }
    if (!(p.period > 0 && std::isfinite(p.period) && std::isfinite(p.offset) &&
          std::abs(p.tilt) < 1.57079632679))
        throw std::invalid_argument("Invalid lenticular calibration");
    std::vector<uint8_t> result(size);
    const double step = 3 * std::tan(p.tilt);
    for (unsigned y = 0; y < p.height; ++y) {
        for (unsigned x3 = 0; x3 < 3 * p.width; ++x3) {
            double d = std::fmod(x3 + y * step - p.offset, p.period);
            if (d < 0) d += p.period;
            const unsigned view = std::min(p.views - 1, unsigned((d / p.period) * p.views));
            result[size_t(y) * 3 * p.width + x3] = uint8_t(p.reverse ? p.views - 1 - view : view);
        }
    }
    return result;
}

std::vector<unsigned> make_lut(const Panel &p, bool remap, std::vector<uint16_t> *starts) {
    const auto map = view_indices(p);
    const auto nx = (p.width + tile - 1) / tile, ny = (p.height + tile - 1) / tile;
    std::vector<unsigned> lut(size_t(nx) * ny * slots, invalid_slot);
    if (starts) starts->resize(remap ? size_t(nx) * ny * (p.views + 1) : 0);
    // Counting sort is stable, handles repeated view IDs and never crosses tiles.
    for (unsigned t = 0; t < nx * ny; ++t) {
        auto *out = lut.data() + size_t(t) * slots;
        std::array<unsigned, 257> offsets{};
        std::array<unsigned, slots> entries;
        unsigned count = 0;
        for (unsigned v = 0; v < tile && t / nx * tile + v < p.height; ++v) {
            const unsigned y = t / nx * tile + v;
            for (unsigned u = 0; u < 3 * tile && t % nx * tile * 3 + u < p.width * 3; ++u) {
                const unsigned x3 = t % nx * tile * 3 + u;
                const unsigned view = map[y * p.width * 3 + x3];
                entries[count++] = (view << 16) | (v * tile * 3 + u);
                ++offsets[view + 1];
            }
        }
        if (remap) {
            for (unsigned i = 1; i <= p.views; ++i) offsets[i] += offsets[i - 1];
            if (starts) {
                auto *row = starts->data() + t * (p.views + 1);
                for (unsigned i = 0; i <= p.views; ++i) row[i] = uint16_t(offsets[i]);
            }
            for (unsigned i = 0; i < count; ++i) {
                const auto e = entries[i];
                out[offsets[e >> 16]++] = e;
            }
        } else {
            std::copy_n(entries.begin(), count, out);
        }
    }
    return lut;
}

} // namespace vision::coherent
