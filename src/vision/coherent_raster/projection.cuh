#pragma once

#include "coherent_raster.h"
#include <cuda_runtime.h>

namespace vision::coherent::gpu {

struct Shape {
    float4 center; // world mean and activated opacity
    Vec3 diag;     // diagonal and off-diagonal entries of R S S^T R^T
    Vec3 off;      // xy, xz, yz
};

struct Attributes {
    float4 conic; // inverse 2D covariance (xx, xy, yy), opacity
    float4 rgbz;  // SH evaluated at the representative camera and positive view-space z
};

__device__ inline float inner(Vec3 a, Vec3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
__device__ inline Vec3 times(Vec3 a, float k) {
    return {a.x * k, a.y * k, a.z * k};
}
__device__ inline Vec3 diff(Vec3 a, Vec3 b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
__device__ inline Vec3 multiply(const Shape &s, Vec3 v) {
    return {s.diag.x * v.x + s.off.x * v.y + s.off.y * v.z,
            s.off.x * v.x + s.diag.y * v.y + s.off.z * v.z,
            s.off.y * v.x + s.off.z * v.y + s.diag.z * v.z};
}

// Run once at upload. Store SH coefficient-major for adjacent projection threads.
__global__ void prepare_cloud(const Gaussian *cloud, unsigned count, unsigned base,
                              unsigned n, Shape *shapes, Vec3 *coeffs) {
    const unsigned r = blockIdx.x * blockDim.x + threadIdx.x;
    if (r >= count) return;
    const auto &g = cloud[r];
    const float w = g.rotation[0], x = g.rotation[1], y = g.rotation[2], z = g.rotation[3];
    const Vec3 s = g.scale;
    const Vec3 a{(1 - 2 * (y * y + z * z)) * s.x, 2 * (x * y - w * z) * s.y, 2 * (x * z + w * y) * s.z};
    const Vec3 b{2 * (x * y + w * z) * s.x, (1 - 2 * (x * x + z * z)) * s.y, 2 * (y * z - w * x) * s.z};
    const Vec3 c{2 * (x * z - w * y) * s.x, 2 * (y * z + w * x) * s.y, (1 - 2 * (x * x + y * y)) * s.z};
    const unsigned i = base + r;
    shapes[i] = {make_float4(g.position.x, g.position.y, g.position.z, g.opacity),
                 {inner(a, a), inner(b, b), inner(c, c)},
                 {inner(a, b), inner(a, c), inner(b, c)}};
    for (unsigned k = 0; k < 16; ++k) coeffs[k * n + i] = g.sh[k];
}

__device__ inline Vec3 color(const Vec3 *sh, unsigned n, Vec3 dir) {
    const Vec3 d = times(dir, rsqrtf(inner(dir, dir)));
    const float x = d.x, y = d.y, z = d.z;
    const float xx = x * x, yy = y * y, zz = z * z;
    // Real spherical harmonics, degree 0..3, in 3DGS PLY order.
    const float basis[16] = {
        .2820947918f, -.4886025119f * y, .4886025119f * z, -.4886025119f * x,
        1.092548431f * x * y, -1.092548431f * y * z, .3153915653f * (2 * zz - xx - yy),
        -1.092548431f * x * z, .5462742153f * (xx - yy),
        -.5900435899f * y * (3 * xx - yy), 2.890611443f * x * y * z,
        -.4570457995f * y * (4 * zz - xx - yy), .3731763326f * z * (2 * zz - 3 * xx - 3 * yy),
        -.4570457995f * x * (4 * zz - xx - yy), 1.445305721f * z * (xx - yy),
        -.5900435899f * x * (xx - 3 * yy)};
    Vec3 out{.5f, .5f, .5f};
    #pragma unroll
    for (int k = 0; k < 16; ++k) {
        const Vec3 value = sh[k * n];
        out.x += value.x * basis[k];
        out.y += value.y * basis[k];
        out.z += value.z * basis[k];
    }
    return {fmaxf(0, out.x), fmaxf(0, out.y), fmaxf(0, out.z)};
}

__device__ inline Vec3 delta(const float4 &p, const Camera &c) {
    return {p.x - c.eye.x, p.y - c.eye.y, p.z - c.eye.z};
}

// Eq. (5): never approximate parallax with the representative's mean.
__global__ void project_means(const Shape *shapes, unsigned n, const Camera *cameras, float2 *means) {
    const unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= n) return;
    const Camera c = cameras[blockIdx.y];
    const Vec3 d = delta(shapes[i].center, c);
    const float z = inner(d, c.forward);
    const float2 uv = (z > c.near_z && z <= c.far_z)
        ? make_float2(c.fx * inner(d, c.right) / z + c.cx, c.fy * inner(d, c.down) / z + c.cy)
        : make_float2(CUDART_INF_F, CUDART_INF_F);
    means[blockIdx.y * n + i] = uv;
}

// Eq. (6): one Jacobian, depth and SH evaluation per Gaussian and cluster.
__global__ void project_shared(const Shape *shapes, const Vec3 *sh, unsigned n,
                               const Camera *cameras, unsigned views, unsigned size,
                               unsigned width, unsigned height, Attributes *out) {
    const unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= n) return;
    const unsigned id = blockIdx.y * n + i;
    const Camera c = cameras[min(blockIdx.y * size + size / 2, views - 1)];
    const Shape g = shapes[i];
    const Vec3 d = delta(g.center, c);
    const float z = inner(d, c.forward);
    if (!(z > c.near_z && z <= c.far_z && g.center.w >= 1.f / 255)) {
        out[id] = {};
        return;
    }
    // Differentiate pinhole projection in world coordinates. Limit the Jacobian
    // outside the image, as in 3DGS, without clamping the projected mean.
    const float u = fminf((1.15f * width - c.cx) / c.fx,
                          fmaxf((-.15f * width - c.cx) / c.fx, inner(d, c.right) / z));
    const float v = fminf((1.15f * height - c.cy) / c.fy,
                          fmaxf((-.15f * height - c.cy) / c.fy, inner(d, c.down) / z));
    const Vec3 jx = times(diff(c.right, times(c.forward, u)), c.fx / z);
    const Vec3 jy = times(diff(c.down, times(c.forward, v)), c.fy / z);
    const Vec3 sx = multiply(g, jx), sy = multiply(g, jy);
    const float a = inner(jx, sx) + .3f, b = inner(jx, sy), e = inner(jy, sy) + .3f;
    const float det = a * e - b * b;
    if (!(det > 0 && isfinite(det))) {
        out[id] = {};
        return;
    }
    const Vec3 rgb = color(sh + i, n, d);
    out[id] = {make_float4(e / det, -b / det, a / det, g.center.w), make_float4(rgb.x, rgb.y, rgb.z, z)};
}

} // namespace vision::coherent::gpu
