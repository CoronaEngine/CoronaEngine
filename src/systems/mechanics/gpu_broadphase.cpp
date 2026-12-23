#include "gpu_broadphase.h"
#include "gpu_performance.h"
#include "gpu_repeated_kernel.h"

#include <Horizon.h>
#include "dsl/dsl.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <limits>
#include <stdexcept>

namespace Corona::Systems {
namespace {
using ocarina::Bool;
using ocarina::Float;
using ocarina::Uint;
using ocarina::dispatch_dim;
using ocarina::dispatch_id;
using FloatBuffer = ocarina::Buffer<float>;
using UIntBuffer = ocarina::Buffer<std::uint32_t>;
using Floats = ocarina::BufferVar<float>;
using UInts = ocarina::BufferVar<std::uint32_t>;
// A padded power of two must fit the Vulkan minimum 65,535 X workgroups.
constexpr std::uint32_t max_members = 1u << 21;
constexpr std::uint32_t invalid = std::numeric_limits<std::uint32_t>::max();

HardwareBuffer buffer(std::size_t words, bool host_visible = false) {
    if (words > UINT32_MAX) throw std::length_error("GPU word count exceeds Horizon's limit");
    const auto count = static_cast<uint32_t>(std::max<std::size_t>(words, 1));
    constexpr auto usage = HardwareBuffer::Usage::StorageBuffer;
    return host_visible ? HardwareBuffer(count, sizeof(uint32_t), usage)
                        : HardwareBuffer::deviceLocal(count, sizeof(uint32_t), usage);
}
// Count and fill build distinct kernels from the same sweep. This page exists
// only while recording the fill AST; count needs no prefix read or page bounds.
struct SweepPage {
    const UInts& prefix;
    const Uint& begin;
    const Uint& end;
};

void sweep(const UInts& members, const Floats& bounds, UInts& output, const Uint& axis,
           const SweepPage* page = nullptr) {
    const Uint i = dispatch_id();
    const Uint count = dispatch_dim().x;
    Uint offset = 0u;
    if (page) {
        $if(i > 0u) { offset = page->prefix.read(i - 1u, false); }
        $if(offset >= page->end || page->prefix.read(i, false) <= page->begin) { $return(); }
    }
    const Uint scene = members.read(i * 2u, false);
    const Uint body = members.read(i * 2u + 1u, false);
    const Uint base = body * 6u;
    Uint j = i + 1u;
    Uint found = 0u;
    $while(j < count) {
        const Uint other = members.read(j * 2u + 1u, false);
        const Uint other_base = other * 6u;
        // Sorted minima allow us to stop at the first disjoint interval.
        $if(members.read(j * 2u, false) != scene ||
            bounds.read(other_base + axis, false) > bounds.read(base + axis + 3u, false)) { $break; }
        Bool overlap = body != other;
        for (std::uint32_t a = 0; a < 3; ++a) {
            overlap = overlap &&
                      bounds.read(base + a, false) <= bounds.read(other_base + a + 3u, false) &&
                      bounds.read(other_base + a, false) <= bounds.read(base + a + 3u, false);
        }
        $if(overlap) {
            if (page) {
                const Uint destination = offset + found;
                $if(destination >= page->begin && destination < page->end) {
                    const Uint word = (destination - page->begin) * 2u;
                    output.write(word, ocarina::min(body, other), false);
                    output.write(word + 1u, ocarina::max(body, other), false);
                }
            }
            ++found;
        }
        ++j;
        if (page) {
            $if(offset + found >= page->end) { $break; }
        }
    }
    if (!page) output.write(i, found, false);
}

struct BroadphaseKernels {
    RepeatedMechanicsKernel<UIntBuffer, UIntBuffer, FloatBuffer, std::uint32_t, std::uint32_t, std::uint32_t> sort;
    MechanicsKernel<UIntBuffer, FloatBuffer, UIntBuffer, std::uint32_t> count_pairs;
    MechanicsKernel<UIntBuffer, FloatBuffer, UIntBuffer, UIntBuffer,
                    std::uint32_t, std::uint32_t, std::uint32_t> fill_pairs;
    RepeatedMechanicsKernel<UIntBuffer, UIntBuffer, std::uint32_t> scan;

    BroadphaseKernels() {
        // Each bitonic compare writes a separate destination, so no cross-group
        // barrier or in-place aliasing is needed.
        sort.compile("mechanics-broadphase-sort",
                     [](UInts input, UInts output, Floats bounds, Uint axis, Uint level, Uint stride) {
            const Uint i = dispatch_id();
            const Uint other = i ^ stride;
            const Uint scene_a = input.read(i * 2u, false);
            const Uint body_a = input.read(i * 2u + 1u, false);
            const Uint scene_b = input.read(other * 2u, false);
            const Uint body_b = input.read(other * 2u + 1u, false);
            Bool before = scene_a < scene_b;
            // Padding sorts last and never dereferences an invalid body index.
            $if(scene_a == scene_b && scene_a != invalid) {
                const Float a = bounds.read(body_a * 6u + axis, false);
                const Float b = bounds.read(body_b * 6u + axis, false);
                before = a < b || (a == b && body_a < body_b);
            }
            const Bool ascending = (i & level) == 0u;
            const Bool lower = (i & stride) == 0u;
            const Bool choose_self = (ascending == lower) == before;
            output.write(i * 2u, ocarina::select(choose_self, scene_a, scene_b), false);
            output.write(i * 2u + 1u, ocarina::select(choose_self, body_a, body_b), false);
        });
        count_pairs.compile("mechanics-broadphase-count", [](UInts members, Floats bounds, UInts output, Uint axis) {
            sweep(members, bounds, output, axis);
        });
        fill_pairs.compile("mechanics-broadphase-fill",
                           [](UInts members, Floats bounds, UInts prefix, UInts output,
                              Uint axis, Uint begin, Uint end) {
            const SweepPage page{prefix, begin, end};
            sweep(members, bounds, output, axis, &page);
        });
        // Hillis-Steele inclusive scan. Reserve UINT_MAX as an explicit overflow
        // sentinel so wraparound can never masquerade as a small list.
        scan.compile("mechanics-broadphase-scan", [](UInts input, UInts output, Uint stride) {
            const Uint i = dispatch_id();
            Uint a = input.read(i, false);
            $if(i >= stride) {
                const Uint b = input.read(i - stride, false);
                $if(b > invalid - a) { a = invalid; }
                $else { a += b; }
            }
            output.write(i, a, false);
        });
    }
};

// Reuse allocations while avoiding permanent retention after a large scene.
struct Workspace {
    std::size_t capacity{};
    HardwareBuffer data;
    void ensure(std::size_t words, bool host_visible = false) {
        if (capacity >= words && capacity <= std::max<std::size_t>(4096, words * 4)) return;
        data = buffer(words, host_visible);
        capacity = words;
    }
};
}  // namespace

#ifdef CORONA_MECHANICS_EMBED_SPIRV
void precompile_broadphase() {
    BroadphaseKernels{};
}
#endif

struct GpuBroadphasePipeline::Impl {
    HardwareExecutor executor;
    Options options;
    BroadphaseKernels kernels;
    Workspace bounds, bounds_upload, members_upload, members[2], prefix[2];
    Workspace output, readback, total;
    bool poisoned{};
    std::uint64_t submissions{};

    explicit Impl(Options value) : options(value) {
        // An 8-byte pair page must fit Vulkan's minimum 128 MiB storage range.
        if (!options.pair_page_capacity || options.pair_page_capacity > (1u << 24))
            throw std::invalid_argument("Invalid GPU broadphase pair page capacity");
    }
    struct Recording {
        Impl& owner;
        int exceptions{std::uncaught_exceptions()};
        ~Recording() {
            if (std::uncaught_exceptions() > exceptions) owner.poisoned = true;
        }
    };
    void usable() const {
        if (poisoned) throw std::runtime_error("GPU broadphase submission is unconfirmed");
    }
    void finish(HardwareExecutor& stream) {
        poisoned = true;
        {
            GpuPerformance::OperationScope timing{GpuPerformance::Operation::Commit};
            stream.commit();
        }
        ++submissions;
        {
            GpuPerformance::OperationScope timing{GpuPerformance::Operation::Wait};
            stream.wait();
        }
        poisoned = false;
    }
};

GpuBroadphasePipeline::GpuBroadphasePipeline() : GpuBroadphasePipeline(Options{}) {}
GpuBroadphasePipeline::GpuBroadphasePipeline(Options options) : impl_(std::make_unique<Impl>(options)) {}
GpuBroadphasePipeline::~GpuBroadphasePipeline() = default;
std::uint64_t GpuBroadphasePipeline::submission_count() const noexcept { return impl_->submissions; }

std::vector<GpuBroadphasePipeline::Pair> GpuBroadphasePipeline::pairs(
    std::span<const Body> bodies, std::span<const Scene> scenes) {
    GpuPerformance::Scope performance{"broadphase"};
    GpuPerformance::record_work_items(bodies.size());
    impl_->usable();
    // Validate every input, even unreferenced bodies and singleton scenes,
    // before allocating/replacing any device cache or submitting commands.
    if (bodies.size() > max_members || scenes.size() >= invalid)
        throw std::length_error("GPU broadphase input exceeds supported body count or scene indexing");
    for (const auto& body : bodies) {
        for (std::size_t axis = 0; axis < 3; ++axis) {
            if (!std::isfinite(body.min[axis]) || !std::isfinite(body.max[axis]) || body.min[axis] > body.max[axis])
                throw std::invalid_argument("Invalid GPU broadphase bounds");
        }
    }
    std::vector<std::uint32_t> metadata;
    std::array<double, 3> center_min, center_max;
    center_min.fill(std::numeric_limits<double>::infinity());
    center_max.fill(-std::numeric_limits<double>::infinity());
    for (std::size_t scene = 0; scene < scenes.size(); ++scene) {
        const auto indices = scenes[scene].bodies;
        for (const auto index : indices)
            if (index >= bodies.size()) throw std::invalid_argument("GPU broadphase scene body index is out of range");
        std::vector<std::uint32_t> unique(indices.begin(), indices.end());
        std::sort(unique.begin(), unique.end());
        unique.erase(std::unique(unique.begin(), unique.end()), unique.end());
        if (unique.size() < 2) continue;
        if (unique.size() > max_members - metadata.size() / 2)
            throw std::length_error("GPU broadphase scene membership exceeds supported dispatch size");
        for (const auto index : unique) {
            metadata.push_back(static_cast<std::uint32_t>(scene));
            metadata.push_back(index);
            for (std::size_t a = 0; a < 3; ++a) {
                const double center = (double(bodies[index].min[a]) + double(bodies[index].max[a])) * .5;
                center_min[a] = std::min(center_min[a], center);
                center_max[a] = std::max(center_max[a], center);
            }
        }
    }
    if (metadata.empty()) return {};
    const auto count = static_cast<std::uint32_t>(metadata.size() / 2);
    std::uint32_t padded = 1, axis = 0;
    while (padded < count) padded *= 2;
    for (std::uint32_t a = 1; a < 3; ++a)
        if (center_max[a] - center_min[a] > center_max[axis] - center_min[axis]) axis = a;
    metadata.resize(std::size_t(padded) * 2, invalid);
    std::vector<float> bounds;
    bounds.reserve(bodies.size() * 6);
    for (const auto& body : bodies) {
        bounds.insert(bounds.end(), body.min.begin(), body.min.end());
        bounds.insert(bounds.end(), body.max.begin(), body.max.end());
    }

    auto& p = *impl_;
    p.bounds.ensure(bounds.size());
    p.bounds_upload.ensure(bounds.size(), /*host_visible=*/true);
    p.members_upload.ensure(metadata.size(), /*host_visible=*/true);
    for (auto& workspace : p.members) workspace.ensure(metadata.size());
    for (auto& workspace : p.prefix) workspace.ensure(count);
    p.total.ensure(1, /*host_visible=*/true);
    if (!p.bounds_upload.data.copyFromData(bounds.data(), std::span(bounds).size_bytes()) ||
        !p.members_upload.data.copyFromData(metadata.data(), std::span(metadata).size_bytes()))
        throw std::runtime_error("GPU broadphase upload failed");

    unsigned sorted = 0, scanned = 0;
    {
        Impl::Recording recording{p};
        auto& stream = p.executor;
        GpuPerformance::record_upload((bounds.size() + metadata.size()) * sizeof(float));
        stream << p.bounds_upload.data.copyTo(p.bounds.data, 0, 0, bounds.size() * sizeof(float));
        stream << p.members_upload.data.copyTo(p.members[0].data, 0, 0, metadata.size() * sizeof(std::uint32_t));
        std::size_t sort_pass = 0, scan_pass = 0;
        for (std::uint32_t level = 2; level <= padded; level *= 2) {
            for (std::uint32_t stride = level / 2; stride; stride /= 2) {
                p.kernels.sort.record(stream, sort_pass++, padded, p.members[sorted].data, p.members[1u - sorted].data,
                                      p.bounds.data, axis, level, stride);
                sorted = 1u - sorted;
            }
        }
        p.kernels.count_pairs.record(stream, count, p.members[sorted].data, p.bounds.data, p.prefix[0].data, axis);
        for (std::uint32_t stride = 1; stride < count; stride *= 2) {
            p.kernels.scan.record(stream, scan_pass++, count, p.prefix[scanned].data, p.prefix[1u - scanned].data, stride);
            scanned = 1u - scanned;
        }
        GpuPerformance::record_readback(sizeof(std::uint32_t));
        stream << p.prefix[scanned].data.copyTo(p.total.data,
                                       std::size_t(count - 1) * sizeof(std::uint32_t), 0, sizeof(std::uint32_t));
        p.finish(stream);
    }
    std::uint32_t total{};
    if (!p.total.data.copyToData(std::span(&total, 1)))
        throw std::runtime_error("GPU broadphase pair count readback failed");
    if (total == invalid) throw std::length_error("GPU broadphase pair count exceeds 32-bit output indexing");
    if (!total) return {};
    std::vector<Pair> result;
    if (total > result.max_size()) throw std::length_error("GPU broadphase pair output exceeds host address space");
    result.resize(total);
    const auto capacity = std::min(total, p.options.pair_page_capacity);
    p.output.ensure(std::size_t(capacity) * 2);
    p.readback.ensure(std::size_t(capacity) * 2, /*host_visible=*/true);
    for (std::uint32_t begin = 0; begin < total;) {
        const auto page_count = std::min(capacity, total - begin);
        {
            Impl::Recording recording{p};
            auto& stream = p.executor;
            p.kernels.fill_pairs.record(stream, count, p.members[sorted].data, p.bounds.data,
                                        p.prefix[scanned].data, p.output.data, axis, begin, begin + page_count);
            GpuPerformance::record_readback(std::size_t(page_count) * sizeof(Pair));
            stream << p.output.data.copyTo(p.readback.data, 0, 0, std::size_t(page_count) * sizeof(Pair));
            p.finish(stream);
        }
        if (!p.readback.data.copyToData(std::span(result).subspan(begin, page_count)))
            throw std::runtime_error("GPU broadphase pair readback failed");
        begin += page_count;
    }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}
}  // namespace Corona::Systems
