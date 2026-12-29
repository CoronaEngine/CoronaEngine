#pragma once

#include "projection.cuh"

namespace vision::coherent::gpu {

using Key = unsigned long long;

struct Batch {
    unsigned n, views, cluster_size, clusters, first_cluster, bits;
    unsigned width, height, tiles_x, tiles_y;
    unsigned row_begin, row_end;
};

struct Ellipse {
    float rx, ry, slope, edge_y, inv_a, det_a, cutoff;
};

// Restrict the opacity ellipse to a horizontal tile strip. x extrema occur
// on the strip edges or at unconstrained tangencies. This is the analytic
// ellipse/tile intersection used by AccuTile, not a circular radius test.
__device__ inline float extent(const Ellipse &e, float y) {
    return sqrtf(fmaxf(0.f, (e.cutoff - e.det_a * y * y) * e.inv_a));
}

__device__ inline unsigned strip_mask(const Ellipse &e, float2 mean, float top, float bottom,
                                      int x0, int x1) {
    if (!isfinite(mean.x) || !isfinite(mean.y)) return 0;
    const float lo = top - mean.y, hi = bottom - mean.y;
    if (lo > e.ry || hi < -e.ry) return 0;
    const float a = fmaxf(lo, fminf(hi, -e.edge_y));
    const float b = fmaxf(lo, fminf(hi, e.edge_y));
    const float left = mean.x + e.slope * a - extent(e, a);
    const float right = mean.x + e.slope * b + extent(e, b);
    if (left >= x1 * tile || right < x0 * tile) return 0;
    const int start = __float2int_rd(fmaxf(left / tile, float(x0))) - x0;
    const int end = __float2int_rd(fminf(right / tile, float(x1 - 1))) - x0;
    if (start > end) return 0;
    return (~0u << start) & (~0u >> (31 - end));
}

// Each thread visits all means for one (Gaussian,cluster). OR-ing strip
// masks prevents duplicates and preserves gaps between non-overlapping views.
// Exactly the same traversal is used to size the scan and to write the pairs.
template<bool emit>
__global__ void build_pairs(Batch b, const float2 *means, const Attributes *attrs,
                            Key *offsets, Key *keys, unsigned *ids) {
    const unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= b.n) return;
    const unsigned k = blockIdx.y;
    const unsigned p = k * b.n + i;
    if constexpr (!emit) offsets[p] = 0;
    const auto attr = attrs[p];
    const auto c = attr.conic;
    if (c.w < 1.f / 255) return;
    const float det = c.x * c.z - c.y * c.y;
    if (!(det > 0)) return;
    // q(x) <= 2 log(255 * opacity) is the complete support accepted by blend().
    // Outward rounding guards against losing a sample at a tangent.
    const float q = 2.f * logf(255.f * c.w) + 1e-4f;
    const float rx = sqrtf(q * c.z / det), ry = sqrtf(q * c.x / det);
    const Ellipse e{rx, ry, -c.y / c.x, -c.y * rx / c.z, 1.f / c.x, det / c.x, q};
    const unsigned first = k * b.cluster_size;
    const unsigned last = min(b.views, first + b.cluster_size);
    float min_x = float(b.width), max_x = -1.f, min_y = float(b.height), max_y = -1.f;
    for (unsigned j = first; j < last; ++j) {
        const auto m = means[j * b.n + i];
        if (!isfinite(m.x) || !isfinite(m.y) ||
            m.x + rx < 0 || m.x - rx >= b.width || m.y + ry < 0 || m.y - ry >= b.height) continue;
        min_x = fminf(min_x, m.x - rx);
        max_x = fmaxf(max_x, m.x + rx);
        min_y = fminf(min_y, m.y - ry);
        max_y = fmaxf(max_y, m.y + ry);
    }
    if (max_x < min_x) return;
    const unsigned y0 = max(b.row_begin, __float2uint_rd(fmaxf(0.f, min_y / tile)));
    const unsigned y1 = min(b.row_end, 1 + __float2uint_rd(fminf(float(b.tiles_y - 1), max_y / tile)));
    const int x0 = __float2int_rd(fmaxf(0.f, min_x / tile));
    const int x1 = 1 + __float2int_rd(fminf(float(b.tiles_x - 1), max_x / tile));
    unsigned cursor = 0;
    if constexpr (emit) cursor = p == 0 ? 0 : unsigned(offsets[p - 1]);
    for (unsigned y = y0; y < y1; ++y) {
        const float top = float(y * tile), bottom = float(min((y + 1) * tile, b.height));
        for (int x = x0; x < x1; x += 32) {
            const int end = min(x + 32, x1);
            unsigned mask = 0;
            for (unsigned j = first; j < last; ++j) {
                mask |= strip_mask(e, means[j * b.n + i], top, bottom, x, end);
                if (mask == (~0u >> (32 - (end - x)))) break;
            }
            if constexpr (emit) {
                while (mask) {
                    const unsigned t = y * b.tiles_x + x + __ffs(mask) - 1;
                    // Eq. (11). Depth is positive, so raw IEEE bits sort front to back.
                    keys[cursor] = (Key(t) << (32 + b.bits)) |
                                (Key(b.first_cluster + k) << 32) | __float_as_uint(attr.rgbz.w);
                    ids[cursor++] = i;
                    mask &= mask - 1;
                }
            } else {
                cursor += __popc(mask);
            }
        }
    }
    if constexpr (!emit) offsets[p] = cursor;
}

__device__ inline unsigned pair_index(Key key, const Batch &b) {
    const unsigned high = unsigned(key >> 32);
    const unsigned t = high >> b.bits;
    const unsigned k = (high & ((1u << b.bits) - 1)) - b.first_cluster;
    return t * b.clusters + k;
}

__global__ void find_ranges(Batch b, unsigned count, const Key *keys, uint2 *ranges) {
    const unsigned r = blockIdx.x * blockDim.x + threadIdx.x;
    if (r >= count) return;
    const unsigned idx = pair_index(keys[r], b);
    if (!r || (keys[r - 1] >> 32) != (keys[r] >> 32)) ranges[idx].x = r;
    if (r + 1 == count || (keys[r + 1] >> 32) != (keys[r] >> 32)) ranges[idx].y = r + 1;
}

} // namespace vision::coherent::gpu
