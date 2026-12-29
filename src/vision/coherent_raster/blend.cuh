#pragma once

#include "tiles.cuh"

namespace vision::coherent::gpu {

__device__ inline float alpha(const float4 &q, const float2 &m, float x, float y) {
    const float dx = x - m.x, dy = y - m.y;
    const float d = dx * (q.x * dx + 2.f * q.y * dy) + q.z * dy * dy;
    if (!(d >= 0 && d < 11.1f)) return 0.f; // 2 log(255) < 11.1 for any activated opacity
    return fminf(.999f, q.w * __expf(-.5f * d));
}

__device__ inline float channel(float x, float y, float z, unsigned u) {
    return u == 0 ? x : (u == 1 ? y : z);
}

__device__ inline unsigned panel_slot(const Batch &b, unsigned t, unsigned local) {
    const unsigned x3 = (t % b.tiles_x) * (3 * tile) + local % (3 * tile);
    const unsigned y = t / b.tiles_x * tile + local / (3 * tile);
    return y * (3 * b.width) + x3;
}

// One thread owns one RGB slot. The only scattered store is the final intensity.
// The selected view changes the mean; the cluster controls conic, SH and sorting.
__device__ inline void shade(const Batch &b, unsigned t, unsigned e, unsigned view, unsigned k,
                             const uint2 *ranges, const unsigned *ids, const float2 *means,
                             const Attributes *attrs, Vec3 bg, float *out) {
    const unsigned local = e & 0xffff;
    const unsigned u = local % 3;
    const unsigned slot = panel_slot(b, t, local);
    const float x = (t % b.tiles_x) * tile + (local / 3) % tile + .5f;
    const float y = (t / b.tiles_x) * tile + local / (3 * tile) + .5f;
    const uint2 span = ranges[t * b.clusters + k];
    means += view * b.n;
    attrs += k * b.n;
    float value = 0.f, T = 1.f;
    for (unsigned r = span.x; r < span.y; ++r) {
        const auto id = ids[r];
        const float a = alpha(attrs[id].conic, means[id], x, y);
        if (a < 1.f / 255) continue;
        const auto c = attrs[id].rgbz;
        value += T * a * channel(c.x, c.y, c.z, u);
        T *= 1.f - a;
        if (T < 1e-4f) break;
    }
    out[slot] = value + T * channel(bg.x, bg.y, bg.z, u);
}

__global__ void blend_slots(Batch b, const unsigned *lut, const uint2 *ranges, const unsigned *ids,
                            const float2 *means, const Attributes *attrs, Vec3 bg, float *out) {
    const unsigned t = b.row_begin * b.tiles_x + blockIdx.x;
    const unsigned e = lut[t * slots + threadIdx.x];
    if (e == invalid_slot) return;
    const unsigned view = (e >> 16) - b.first_cluster * b.cluster_size;
    if (view >= b.views) return;
    shade(b, t, e, view, view / b.cluster_size, ranges, ids, means, attrs, bg, out);
}

// Each block owns one contiguous tile/cluster interval of the remapped LUT.
// Even for streamed batches, no thread is launched for an unrelated view.
__global__ void blend_remapped(Batch b, const unsigned *lut, const uint16_t *starts, unsigned stride,
                               const uint2 *ranges, const unsigned *ids, const float2 *means,
                               const Attributes *attrs, Vec3 bg, float *out) {
    const unsigned t = b.row_begin * b.tiles_x + blockIdx.x;
    const unsigned k = blockIdx.y;
    const unsigned base = b.first_cluster * b.cluster_size;
    const auto *row = starts + t * stride + base;
    const unsigned first = row[k * b.cluster_size];
    const unsigned last = row[min(b.views, (k + 1) * b.cluster_size)];
    for (unsigned r = first + threadIdx.x; r < last; r += blockDim.x) {
        const unsigned e = lut[t * slots + r];
        shade(b, t, e, (e >> 16) - base, k, ranges, ids, means, attrs, bg, out);
    }
}

__global__ void blend_rgb(Batch b, const uint2 *ranges, const unsigned *ids, const float2 *means,
                          const Attributes *attrs, Vec3 bg, float *out) {
    constexpr unsigned chunk = tile * tile;
    __shared__ float2 center[chunk];
    __shared__ float4 conic[chunk], rgbz[chunk];
    const unsigned t = b.row_begin * b.tiles_x + blockIdx.x;
    const unsigned x = t % b.tiles_x * tile + threadIdx.x % tile;
    const unsigned y = t / b.tiles_x * tile + threadIdx.x / tile;
    const auto span = ranges[t]; // this path submits a single cluster at a time
    Vec3 color{};
    float T = 1.f;
    bool done = x >= b.width || y >= b.height;
    for (unsigned start = span.x; start < span.y; start += chunk) {
        if (__syncthreads_count(!done) == 0) break;
        const unsigned r = start + threadIdx.x;
        if (r < span.y) {
            const unsigned id = ids[r];
            center[threadIdx.x] = means[id];
            conic[threadIdx.x] = attrs[id].conic;
            rgbz[threadIdx.x] = attrs[id].rgbz;
        }
        __syncthreads();
        const unsigned count = min(chunk, span.y - start);
        for (unsigned l = 0; l < count && !done; ++l) {
            const float a = alpha(conic[l], center[l], x + .5f, y + .5f);
            if (a < 1.f / 255) continue;
            const float w = T * a;
            color.x += w * rgbz[l].x;
            color.y += w * rgbz[l].y;
            color.z += w * rgbz[l].z;
            T *= 1.f - a;
            done = T < 1e-4f;
        }
    }
    if (x < b.width && y < b.height) {
        const unsigned pos = (y * b.width + x) * 3;
        out[pos] = color.x + T * bg.x;
        out[pos + 1] = color.y + T * bg.y;
        out[pos + 2] = color.z + T * bg.z;
    }
}

} // namespace vision::coherent::gpu
