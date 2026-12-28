#include "coherent_raster.h"

#include <cuda_runtime.h>
#include <math_constants.h>
#include <cub/device/device_radix_sort.cuh>
#include <cub/device/device_scan.cuh>

#include "blend.cuh"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

namespace vision::coherent {
namespace {

using gpu::Key;
using gpu::Batch;
constexpr size_t MiB = 1024 * 1024;

void checked(cudaError_t rc, const char *operation) {
    if (rc != cudaSuccess)
        throw std::runtime_error(std::string(operation) + ": " + cudaGetErrorString(rc));
}
#define CR_CUDA(call) checked((call), #call)

unsigned bits_for(unsigned count) {
    unsigned bits = 0;
    for (unsigned v = count - 1; v; v >>= 1) ++bits;
    return bits;
}

unsigned blocks(unsigned n) { return (n + 255u) / 256u; }

template<class T>
struct Buffer {
    T *ptr{};
    size_t capacity{};
    Buffer() = default;
    Buffer(const Buffer &) = delete;
    Buffer &operator=(const Buffer &) = delete;
    ~Buffer() { if (ptr) cudaFree(ptr); }

    void reserve(size_t count) {
        if (capacity >= count) return;
        if (ptr) CR_CUDA(cudaFree(ptr));
        ptr = nullptr;
        capacity = 0;
        CR_CUDA(cudaMalloc(&ptr, count * sizeof(T)));
        capacity = count;
    }
    void upload(const T *src, size_t count, cudaStream_t stream) {
        reserve(count);
        CR_CUDA(cudaMemcpyAsync(ptr, src, count * sizeof(T), cudaMemcpyHostToDevice, stream));
    }
    size_t bytes() const { return capacity * sizeof(T); }
};

class Stream {
public:
    cudaStream_t handle{};
    Stream() { CR_CUDA(cudaStreamCreateWithFlags(&handle, cudaStreamNonBlocking)); }
    ~Stream() { cudaStreamDestroy(handle); }
    void wait() const { CR_CUDA(cudaStreamSynchronize(handle)); }
};

enum class Mode { interlaced, view };

} // namespace

struct Renderer::Impl {
    Stream queue;
    Options opt;
    unsigned width, height, views, nx, ny, n;
    size_t work_budget{};
    Buffer<gpu::Shape> shapes;
    Buffer<Vec3> coeffs;
    Buffer<Camera> cameras;
    Buffer<unsigned> lut;
    Buffer<uint16_t> starts;
    Buffer<float> output;
    Buffer<float2> means;
    Buffer<gpu::Attributes> attrs;
    Buffer<Key> offsets, keys[2];
    Buffer<unsigned> ids[2];
    Buffer<uint2> ranges;
    Buffer<unsigned char> scratch;

    Impl(const std::vector<Gaussian> &cloud, const Panel &panel, Options options)
        : opt(options), width(panel.width), height(panel.height), views(panel.views),
          nx((width + tile - 1) / tile), ny((height + tile - 1) / tile), n(unsigned(cloud.size())) {
        if (!opt.cluster_size || opt.cluster_size > 256 || cloud.empty() || cloud.size() > 20'000'000)
            throw std::invalid_argument("Expected 1..20M Gaussians and cluster size in 1..256");
        std::vector<uint16_t> prefix;
        const auto mapping = make_lut(panel, opt.remap, &prefix);
        const auto stream = queue.handle;
        lut.upload(mapping.data(), mapping.size(), stream);
        if (!prefix.empty()) starts.upload(prefix.data(), prefix.size(), stream);
        output.reserve(size_t(width) * height * 3);
        cameras.reserve(views);
        shapes.reserve(n);
        coeffs.reserve(size_t(n) * 16);
        {
            Buffer<Gaussian> chunk;
            constexpr unsigned step = 65536;
            for (unsigned i = 0; i < n; i += step) {
                const unsigned count = std::min(n - i, step);
                chunk.upload(cloud.data() + i, count, stream);
                gpu::prepare_cloud<<<blocks(count), 256, 0, stream>>>(
                    chunk.ptr, count, i, n, shapes.ptr, coeffs.ptr);
                CR_CUDA(cudaGetLastError());
            }
            queue.wait();
        }
        size_t free_bytes, total;
        CR_CUDA(cudaMemGetInfo(&free_bytes, &total));
        const size_t reserve = std::min(free_bytes / 5, 384 * MiB);
        work_budget = free_bytes - reserve;
    }

    size_t bytes() const {
        return shapes.bytes() + coeffs.bytes() + cameras.bytes() + lut.bytes() + starts.bytes() + output.bytes() +
               means.bytes() + attrs.bytes() + offsets.bytes() + ranges.bytes() + keys[0].bytes() +
               keys[1].bytes() + ids[0].bytes() + ids[1].bytes() + scratch.bytes();
    }

    unsigned reserve_projection(unsigned size, unsigned clusters) {
        unsigned batch = std::min(clusters, opt.batch_clusters ? opt.batch_clusters : clusters);
        const size_t per_cluster = size_t(n) * (sizeof(gpu::Attributes) + sizeof(Key)) +
                                   size_t(nx) * ny * sizeof(uint2);
        auto projected = [&](unsigned k) {
            return per_cluster * k + size_t(n) * std::min(views, k * size) * sizeof(float2);
        };
        while (batch > 1 && projected(batch) > work_budget / 2) --batch;
        if (projected(batch) + 8 * MiB > work_budget)
            throw std::runtime_error("Insufficient projection memory. Reduce cluster size or scene size.");
        means.reserve(size_t(n) * std::min(views, batch * size));
        attrs.reserve(size_t(n) * batch);
        offsets.reserve(size_t(n) * batch);
        ranges.reserve(size_t(nx) * ny * batch);
        return batch;
    }

    size_t pair_limit() const {
        // Two CUB ping-pong buffers. Leave at least 1/8 for scan/radix temporary storage.
        const auto used = means.bytes() + attrs.bytes() + offsets.bytes() + ranges.bytes();
        if (used >= work_budget) throw std::runtime_error("No remaining sort memory");
        const size_t available = work_budget - used;
        size_t limit = available * 7 / 8 / (2 * (sizeof(Key) + sizeof(unsigned)));
        limit = std::min(limit, size_t(std::numeric_limits<int>::max()));
        return opt.max_pairs ? std::min(limit, size_t(opt.max_pairs)) : limit;
    }

    Key count_pairs(Batch b) {
        const auto stream = queue.handle;
        const unsigned entries = b.n * b.clusters;
        const dim3 grid(blocks(b.n), b.clusters);
        gpu::build_pairs<false><<<grid, 256, 0, stream>>>(b, means.ptr, attrs.ptr, offsets.ptr, nullptr, nullptr);
        CR_CUDA(cudaGetLastError());
        size_t required = 0;
        CR_CUDA(cub::DeviceScan::InclusiveSum(nullptr, required, offsets.ptr, offsets.ptr, entries, stream));
        scratch.reserve(required);
        CR_CUDA(cub::DeviceScan::InclusiveSum(scratch.ptr, required, offsets.ptr, offsets.ptr, entries, stream));
        Key count{};
        CR_CUDA(cudaMemcpyAsync(&count, offsets.ptr + entries - 1, sizeof(Key), cudaMemcpyDeviceToHost, stream));
        queue.wait();
        return count;
    }

    const unsigned *sort_pairs(Batch b, unsigned count) {
        const auto stream = queue.handle;
        const unsigned start = b.row_begin * b.tiles_x * b.clusters;
        const auto entries = size_t(b.row_end - b.row_begin) * b.tiles_x * b.clusters;
        CR_CUDA(cudaMemsetAsync(ranges.ptr + start, 0, entries * sizeof(uint2), stream));
        if (!count) return nullptr;
        // A small camera movement usually changes the pair count by <1%.
        // Amortize allocation across such changes without exceeding the budget.
        if (keys[0].capacity < count || keys[1].capacity < count ||
            ids[0].capacity < count || ids[1].capacity < count) {
            const auto capacity = std::min(pair_limit(), size_t(count) + count / 16);
            for (auto &buffer : keys) buffer.reserve(capacity);
            for (auto &buffer : ids) buffer.reserve(capacity);
        }
        const dim3 grid(blocks(b.n), b.clusters);
        gpu::build_pairs<true><<<grid, 256, 0, stream>>>(b, means.ptr, attrs.ptr, offsets.ptr, keys[0].ptr, ids[0].ptr);
        CR_CUDA(cudaGetLastError());
        cub::DoubleBuffer<Key> sorted(keys[0].ptr, keys[1].ptr);
        cub::DoubleBuffer<unsigned> values(ids[0].ptr, ids[1].ptr);
        const int end_bit = 32 + b.bits + bits_for(b.tiles_x * b.tiles_y);
        size_t required = 0;
        CR_CUDA(cub::DeviceRadixSort::SortPairs(nullptr, required, sorted, values, int(count), 0, end_bit, stream));
        scratch.reserve(required);
        CR_CUDA(cub::DeviceRadixSort::SortPairs(scratch.ptr, required, sorted, values, int(count), 0, end_bit, stream));
        gpu::find_ranges<<<blocks(count), 256, 0, stream>>>(b, count, sorted.Current(), ranges.ptr);
        CR_CUDA(cudaGetLastError());
        return values.Current();
    }

    void raster_band(Batch b, Mode mode, Stats &stats) {
        const auto stream = queue.handle;
        const auto count = count_pairs(b);
        if (count > pair_limit()) {
            if (b.row_end - b.row_begin == 1)
                throw std::runtime_error("One tile row exceeds the pair budget. Reduce batch_clusters or increase max_pairs.");
            // Split only between tile rows. No truncation, opacity carry, or depth seams.
            const unsigned end = b.row_end;
            b.row_end = (b.row_begin + end) / 2;
            raster_band(b, mode, stats);
            b.row_begin = b.row_end;
            b.row_end = end;
            raster_band(b, mode, stats);
            return;
        }
        const auto *sorted = sort_pairs(b, unsigned(count));
        stats.pairs += count;
        ++stats.bands;
        const unsigned end = b.row_end;
        // Bound a dispatch on Windows display GPUs even with a large panel.
        const unsigned step = std::max(1u, 4096u / b.tiles_x);
        for (; b.row_begin < end; b.row_begin += step) {
            b.row_end = std::min(b.row_begin + step, end);
            const unsigned tiles = (b.row_end - b.row_begin) * b.tiles_x;
            if (mode == Mode::interlaced && opt.remap) {
                // Estimate slots per group for a balanced panel. The strided loop
                // also covers arbitrary optics and unusually large intervals.
                const auto warps = (slots * b.cluster_size + 32 * views - 1) / (32 * views);
                const auto threads = 32 * std::min(8u, warps);
                gpu::blend_remapped<<<dim3(tiles, b.clusters), threads, 0, stream>>>(
                    b, lut.ptr, starts.ptr, views + 1, ranges.ptr, sorted, means.ptr,
                    attrs.ptr, opt.background, output.ptr);
            } else if (mode == Mode::interlaced) {
                gpu::blend_slots<<<tiles, slots, 0, stream>>>(
                    b, lut.ptr, ranges.ptr, sorted, means.ptr, attrs.ptr, opt.background, output.ptr);
            } else {
                gpu::blend_rgb<<<tiles, tile * tile, 0, stream>>>(
                    b, ranges.ptr, sorted, means.ptr, attrs.ptr, opt.background, output.ptr);
            }
            CR_CUDA(cudaGetLastError());
        }
    }

    Stats run(const std::vector<Camera> &cams, Mode mode, unsigned view, std::vector<float> *rgb) {
        if (cams.size() != views || view >= views) throw std::invalid_argument("Camera count or index mismatch");
        for (const auto &c : cams) {
            if (!(c.near_z > 0 && c.far_z > c.near_z && c.fx > 0 && c.fy > 0 &&
                  std::isfinite(c.fx + c.fy + c.cx + c.cy) && std::isfinite(dot(c.eye, c.eye)) &&
                  std::abs(dot(c.forward, c.forward) - 1) < 1e-3f &&
                  std::abs(dot(c.right, c.right) - 1) < 1e-3f && std::abs(dot(c.down, c.down) - 1) < 1e-3f))
                throw std::invalid_argument("Invalid pinhole camera");
        }
        const auto stream = queue.handle;
        const bool single = mode == Mode::view;
        const unsigned size = single ? 1 : opt.cluster_size;
        const unsigned clusters = single ? 1 : (views + size - 1) / size;
        const unsigned batch = reserve_projection(size, clusters);
        Stats stats;
        const auto start = std::chrono::steady_clock::now();
        cameras.upload(cams.data(), views, stream);
        for (unsigned k = 0; k < clusters; k += batch) {
            const unsigned active = std::min(batch, clusters - k);
            const unsigned count = std::min(views - k * size, active * size);
            const Camera *local = cameras.ptr + (single ? view : k * size);
            // The single RGB view still shares its original cluster's covariance, depth and SH.
            const Camera *shared = single ?
                cameras.ptr + representative(view / opt.cluster_size, opt.cluster_size, views) : local;
            const Batch b{n, count, size, active, k, bits_for(clusters), width, height, nx, ny, 0, ny};
            gpu::project_means<<<dim3(blocks(n), count), 256, 0, stream>>>(shapes.ptr, n, local, means.ptr);
            gpu::project_shared<<<dim3(blocks(n), active), 256, 0, stream>>>(
                shapes.ptr, coeffs.ptr, n, shared, count, size, width, height, attrs.ptr);
            CR_CUDA(cudaGetLastError());
            ++stats.batches;
            raster_band(b, mode, stats);
        }
        queue.wait();
        stats.render_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        stats.device_bytes = bytes();
        if (rgb) {
            rgb->resize(output.capacity);
            CR_CUDA(cudaMemcpyAsync(rgb->data(), output.ptr, output.bytes(), cudaMemcpyDeviceToHost, stream));
            queue.wait();
        }
        return stats;
    }
};

Renderer::Renderer(const std::vector<Gaussian> &g, const Panel &p, Options opt)
    : impl_(std::make_unique<Impl>(g, p, opt)) {}
Renderer::~Renderer() = default;
Stats Renderer::render(const std::vector<Camera> &cams, std::vector<float> *rgb) {
    return impl_->run(cams, Mode::interlaced, 0, rgb);
}
Stats Renderer::view(const std::vector<Camera> &cams, unsigned index, std::vector<float> *rgb) {
    return impl_->run(cams, Mode::view, index, rgb);
}

} // namespace vision::coherent
