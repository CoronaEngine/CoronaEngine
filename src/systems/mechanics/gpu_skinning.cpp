#include "gpu_skinning.h"
#include "gpu_performance.h"
#include "gpu_compute_pipeline.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace Corona::Systems {
namespace {

using namespace ocarina;

constexpr std::uint32_t kVertexFloats = 8;
constexpr std::uint32_t kBoundsFloats = 6;
constexpr std::uint32_t kBoundsFanIn = 8;
static_assert(sizeof(Resource::Vertex) == kVertexFloats * sizeof(float));
static_assert(offsetof(Resource::Vertex, position) == 0);
static_assert(offsetof(Resource::Vertex, normal) == 3 * sizeof(float));
static_assert(offsetof(Resource::Vertex, tex_coords) == 6 * sizeof(float));
static_assert(Resource::MAX_BONE_INFLUENCE == 4);

HardwareBuffer make_buffer(std::uint64_t bytes, bool host_visible = false) {
    if (!bytes) return {};
    if (bytes % sizeof(float) || bytes / sizeof(float) > UINT32_MAX)
        throw std::length_error("Invalid skinning buffer size");
    const auto count = static_cast<uint32_t>(bytes / sizeof(float));
    constexpr auto usage = HardwareBuffer::Usage::StorageBuffer;
    return host_visible ? HardwareBuffer(count, sizeof(float), usage)
                        : HardwareBuffer::deviceLocal(count, sizeof(float), usage);
}

void write_buffer(const HardwareBuffer& buffer, std::span<const std::byte> bytes) {
    if (!buffer.copyFromData(bytes.data(), bytes.size())) {
        throw std::runtime_error("GPU skinning upload staging write failed");
    }
}

// Column-major affine palette, four influences per vertex. Preserve the
// eight-float vertex layout so the output is also a render/collision input.
struct SkinKernel {
    MechanicsKernel<Buffer<float>, Buffer<uint>, Buffer<float>, Buffer<float>,
                    Buffer<float>, uint, uint> pipeline;

    SkinKernel() {
        pipeline.compile("mechanics-skin", [](BufferVar<float> bind_vertices, BufferVar<uint> bone_ids,
                                             BufferVar<float> bone_weights, BufferVar<float> palette,
                                             BufferVar<float> output, Uint bone_count, Uint palette_base) {
            Uint vertex = dispatch_id();
            Uint vbase;
            vbase = vertex * Uint(kVertexFloats);
            Float bx, by, bz, bnx, bny, bnz;
            bx = bind_vertices.read(vbase, false);
            by = bind_vertices.read(vbase + 1u, false);
            bz = bind_vertices.read(vbase + 2u, false);
            bnx = bind_vertices.read(vbase + 3u, false);
            bny = bind_vertices.read(vbase + 4u, false);
            bnz = bind_vertices.read(vbase + 5u, false);
            Float px, py, pz, total;
            px = 0.0f; py = 0.0f; pz = 0.0f;
            total = 0.0f;
            std::array<Float, 9> linear;
            for (auto& component : linear) component = 0.0f;

            // A C++ loop intentionally emits four independent AST blocks.
            for (std::uint32_t influence = 0; influence < 4; ++influence) {
                Uint wi, id;
                wi = vertex * 4u + Uint(influence);
                id = bone_ids.read(wi, false);
                Float weight;
                weight = bone_weights.read(wi, false);
                // Negative CPU IDs are stored as UINT_MAX (or another
                // out-of-range uint), so this also rejects negative IDs.
                $if((id < bone_count) && (weight > 0.0f)) {
                    Uint m;
                    m = (palette_base + id) * 16u;
                    Float m0, m1, m2, m4, m5, m6, m8, m9, m10;
                    Float m12, m13, m14;
                    m0 = palette.read(m, false); m1 = palette.read(m + 1u, false);
                    m2 = palette.read(m + 2u, false); m4 = palette.read(m + 4u, false);
                    m5 = palette.read(m + 5u, false); m6 = palette.read(m + 6u, false);
                    m8 = palette.read(m + 8u, false); m9 = palette.read(m + 9u, false);
                    m10 = palette.read(m + 10u, false);
                    m12 = palette.read(m + 12u, false);
                    m13 = palette.read(m + 13u, false);
                    m14 = palette.read(m + 14u, false);
                    px = px + weight * m12;
                    py = py + weight * m13;
                    pz = pz + weight * m14;
                    linear[0] = linear[0] + weight * m0;
                    linear[1] = linear[1] + weight * m1;
                    linear[2] = linear[2] + weight * m2;
                    linear[3] = linear[3] + weight * m4;
                    linear[4] = linear[4] + weight * m5;
                    linear[5] = linear[5] + weight * m6;
                    linear[6] = linear[6] + weight * m8;
                    linear[7] = linear[7] + weight * m9;
                    linear[8] = linear[8] + weight * m10;
                    total = total + weight;
                }
            }
            Float ox, oy, oz, onx, ony, onz;
            ox = bx; oy = by; oz = bz;
            onx = bnx; ony = bny; onz = bnz;
            $if(total > 0.0f) {
                // Reuse the blended linear transform already needed by
                // normals instead of transforming the position four times.
                ox = (linear[0]*bx + linear[3]*by + linear[6]*bz + px) / total;
                oy = (linear[1]*bx + linear[4]*by + linear[7]*bz + py) / total;
                oz = (linear[2]*bx + linear[5]*by + linear[8]*bz + pz) / total;
                // The inverse transpose of the blended affine transform
                // preserves perpendicular normals under nonuniform scaling
                // and shear. Normalization cancels the determinant magnitude.
                Float c0, c1, c2, c3, c4, c5, c6, c7, c8, determinant;
                c0 = linear[4]*linear[8]-linear[5]*linear[7];
                c1 = linear[5]*linear[6]-linear[3]*linear[8];
                c2 = linear[3]*linear[7]-linear[4]*linear[6];
                c3 = linear[7]*linear[2]-linear[8]*linear[1];
                c4 = linear[8]*linear[0]-linear[6]*linear[2];
                c5 = linear[6]*linear[1]-linear[7]*linear[0];
                c6 = linear[1]*linear[5]-linear[2]*linear[4];
                c7 = linear[2]*linear[3]-linear[0]*linear[5];
                c8 = linear[0]*linear[4]-linear[1]*linear[3];
                determinant = linear[0]*c0 + linear[1]*c1 + linear[2]*c2;
                Float nx, ny, nz;
                nx = c0*bnx+c3*bny+c6*bnz;
                ny = c1*bnx+c4*bny+c7*bnz;
                nz = c2*bnx+c5*bny+c8*bnz;
                $if(determinant < 0.0f) { nx = -nx; ny = -ny; nz = -nz; }
                Float length;
                length = sqrt(nx * nx + ny * ny + nz * nz);
                $if(length > 1.0e-8f) {
                    Float inverse;
                    inverse = 1.0f / length;
                    onx = nx * inverse; ony = ny * inverse; onz = nz * inverse;
                }
            }
            output.write(vbase, ox, false);
            output.write(vbase + 1u, oy, false);
            output.write(vbase + 2u, oz, false);
            output.write(vbase + 3u, onx, false);
            output.write(vbase + 4u, ony, false);
            output.write(vbase + 5u, onz, false);
            output.write(vbase + 6u, bind_vertices.read(vbase + 6u, false), false);
            output.write(vbase + 7u, bind_vertices.read(vbase + 7u, false), false);
        });
    }
};

// Each invocation reduces up to eight records, first from vertices and then
// from alternating bounds buffers. Only the final six floats are read back.
struct BoundsKernel {
    MechanicsKernel<Buffer<float>, Buffer<float>, uint> pipeline;

    explicit BoundsKernel(bool vertices = false) {
        pipeline.compile(vertices ? "mechanics-vertex-bounds" : "mechanics-reduce-bounds",
                         [vertices](BufferVar<float> source, BufferVar<float> destination, Uint count) {
            Uint index = dispatch_id();
            Uint first = index * kBoundsFanIn;
            const auto stride = vertices ? kVertexFloats : kBoundsFloats;
            Uint a = first * stride;
            Uint out = index * kBoundsFloats;
            for (std::uint32_t axis = 0; axis < 3; ++axis) {
                const auto upper = axis + (vertices ? 0u : 3u);
                Float low = source.read(a + axis, false);
                Float high = source.read(a + upper, false);
                for (std::uint32_t lane = 1; lane < kBoundsFanIn; ++lane) {
                    $if(first + lane < count) {
                        Uint b = a + lane * stride;
                        low = min(low, source.read(b + axis, false));
                        high = max(high, source.read(b + upper, false));
                    }
                }
                destination.write(out + axis, low, false);
                destination.write(out + axis + 3u, high, false);
            }
        });
    }
};

struct MeshCache {
    std::uint64_t revision{};
    const Resource::Vertex* source_vertices{};
    const Resource::BoneWeights* source_weights{};
    std::uint32_t vertex_count{};
    HardwareBuffer bind, ids, weights, output, bounds[2];
    HardwareBuffer upload_bind, upload_ids, upload_weights;
    HardwareBuffer readback, bounds_readback;
    bool shared_output{};
    bool pending_upload{true};
    bool pose_valid{}, readback_valid{};
    std::uint64_t pose_revision{};
    std::vector<GpuSkinningPipeline::Matrix> finals;
    std::array<float, kBoundsFloats> reduced_bounds{};
    HardwareBuffer vertex_target, storage_target;

    explicit MeshCache(const GpuSkinningPipeline::Request& request)
        : revision(request.revision), source_vertices(request.vertices.data()),
          source_weights(request.weights.data()),
          vertex_count(static_cast<std::uint32_t>(request.vertices.size())) {
        const auto vertex_bytes = request.vertices.size_bytes();
        const auto influence_bytes = request.vertices.size() * 4u * sizeof(float);
        bind = make_buffer(vertex_bytes);
        ids = make_buffer(influence_bytes);
        weights = make_buffer(influence_bytes);
        bind_output(request);
        // First reduction reads positions directly from the skin output. No
        // duplicated per-vertex min/max image of the pose is necessary.
        const auto reduced_count = (request.vertices.size() + kBoundsFanIn - 1u) / kBoundsFanIn;
        bounds[0] = make_buffer(reduced_count * kBoundsFloats * sizeof(float));
        bounds[1] = make_buffer(((reduced_count + kBoundsFanIn - 1u) / kBoundsFanIn) * kBoundsFloats * sizeof(float));
        bounds_readback = make_buffer(kBoundsFloats * sizeof(float), /*host_visible=*/true);
        upload_bind = make_buffer(vertex_bytes, /*host_visible=*/true);
        upload_ids = make_buffer(influence_bytes, /*host_visible=*/true);
        upload_weights = make_buffer(influence_bytes, /*host_visible=*/true);
        std::vector<std::uint32_t> packed_ids(request.vertices.size() * 4u);
        std::vector<float> packed_weights(packed_ids.size());
        for (std::size_t v = 0; v < request.weights.size(); ++v) {
            const auto scaled = request.weights[v].scaled_weights();
            for (std::size_t influence = 0; influence < 4; ++influence) {
                packed_ids[v * 4u + influence] = static_cast<std::uint32_t>(request.weights[v].ids[influence]);
                packed_weights[v * 4u + influence] = scaled[influence];
            }
        }
        write_buffer(upload_bind, std::as_bytes(request.vertices));
        write_buffer(upload_ids, std::as_bytes(std::span(packed_ids)));
        write_buffer(upload_weights, std::as_bytes(std::span(packed_weights)));
    }

    void bind_output(const GpuSkinningPipeline::Request& request) {
        if (request.output_target) {
            if (request.output_target == output) return;
            output = request.output_target;
            shared_output = true;
        } else {
            if (output && !shared_output) return;
            output = make_buffer(request.vertices.size_bytes());
            shared_output = false;
        }
        pose_valid = false;
        readback_valid = false;
    }

    bool matches(const GpuSkinningPipeline::Request& request) const {
        return revision == request.revision && source_vertices == request.vertices.data() &&
               source_weights == request.weights.data() && vertex_count == request.vertices.size();
    }
};

}  // namespace

#ifdef CORONA_MECHANICS_EMBED_SPIRV
void precompile_skinning() {
    SkinKernel{}; BoundsKernel{true}; BoundsKernel{};
}
#endif

struct GpuSkinningPipeline::Impl {
    SkinKernel skin;
    BoundsKernel vertex_bounds{true};
    BoundsKernel reduce;
    HardwareBuffer palette, palette_upload;
    std::size_t palette_capacity{};
    std::unordered_map<std::uint64_t, std::unique_ptr<MeshCache>> meshes;
    bool completion_unknown{};
    std::uint64_t submissions{};


    void ensure_usable() const {
        if (completion_unknown) {
            throw GpuSkinningCompletionError("GPU skinning backend has an unconfirmed submission");
        }
    }

    void upload_palette(std::span<const std::array<float, 16>> finals) {
        const std::size_t required = std::max<std::size_t>(finals.size(), 1u);
        if (required > palette_capacity) {
            palette = make_buffer(required * 16u * sizeof(float));
            palette_upload = make_buffer(required * 16u * sizeof(float), /*host_visible=*/true);
            palette_capacity = required;
        }
        if (!finals.empty()) {
            write_buffer(palette_upload, std::as_bytes(finals));
        } else {
            const std::array<float, 16> dummy{};
            write_buffer(palette_upload, std::as_bytes(std::span(&dummy, 1u)));
        }
    }
};

GpuSkinningPipeline::GpuSkinningPipeline() : impl_(std::make_unique<Impl>()) {}
GpuSkinningPipeline::~GpuSkinningPipeline() = default;

std::vector<GpuSkinningPipeline::Result> GpuSkinningPipeline::update(
    std::span<const Request> requests, std::span<const Matrix> finals) {
    const Batch batch{requests, finals};
    return update_batch(std::span(&batch, 1));
}

std::vector<GpuSkinningPipeline::Result> GpuSkinningPipeline::update_batch(
    std::span<const Batch> batches, const std::function<void()>& release_mesh_inputs) {
    GpuPerformance::Scope performance{"skinning"};
    impl_->ensure_usable();
    struct Work {
        const Request* request;
        std::uint32_t palette_base, bone_count;
        std::span<const Matrix> finals;
        bool skin{}, copy_vertex{}, copy_storage{}, copy_readback{};
    };
    std::vector<Work> work;
    std::unordered_set<std::uint64_t> batch_keys;
    std::size_t palette_size = 0;
    constexpr std::size_t max_palette_size = std::numeric_limits<std::uint32_t>::max() / 16u;
    bool has_work = false;
    // Validate every group before allocating/updating cached GPU resources.
    for (const auto& batch : batches) {
        if (batch.finals.size() > max_palette_size - palette_size) {
            throw std::invalid_argument("GPU skinning combined palette exceeds uint32 indexing");
        }
        for (const auto& matrix : batch.finals)
            for (float value : matrix)
                if (!std::isfinite(value)) throw std::invalid_argument("GPU skinning palette is not finite");
        for (const auto& request : batch.requests) {
            if (!batch_keys.insert(request.key).second) {
                throw std::invalid_argument("GPU skinning batch contains duplicate keys");
            }
            if (request.vertices.size() != request.weights.size()) {
                throw std::invalid_argument("GPU skinning weights must match vertex count");
            }
            if (request.vertices.size() > UINT32_MAX / kVertexFloats) {
                throw std::invalid_argument("GPU skinning vertices exceed uint32 buffer indexing");
            }
            if (request.output_target && request.output_target.getElementCount() * request.output_target.getElementSize() != request.vertices.size_bytes())
                throw std::invalid_argument("GPU skinning output size differs from the mesh");
            for (const auto* target : {&request.vertex_buffer, &request.storage_buffer}) {
                if (*target && target->getElementCount() * target->getElementSize() < request.vertices.size_bytes()) {
                    throw std::invalid_argument("GPU skinning render target is too small");
                }
            }
            has_work |= !request.vertices.empty();
            work.push_back({&request, static_cast<std::uint32_t>(palette_size),
                            static_cast<std::uint32_t>(batch.finals.size()), batch.finals});
        }
        palette_size += batch.finals.size();
    }
    std::vector<Result> results(work.size());
    for (std::size_t i = 0; i < work.size(); ++i) results[i].key = work[i].request->key;
    if (!has_work) {
        if (release_mesh_inputs) release_mesh_inputs();
        return results;
    }

    bool has_skin = false, has_commands = false;
    for (auto& item : work) {
        const auto& request = *item.request;
        if (request.vertices.empty()) continue;
        auto& cached = impl_->meshes[request.key];
        if (!cached || !cached->matches(request)) cached = std::make_unique<MeshCache>(request);
        else cached->bind_output(request);
        item.skin = !request.reuse_unchanged || !cached->pose_valid ||
            !std::equal(item.finals.begin(), item.finals.end(), cached->finals.begin(), cached->finals.end());
        item.copy_vertex = request.vertex_buffer && cached->output != request.vertex_buffer &&
            (item.skin || request.vertex_buffer != cached->vertex_target);
        item.copy_storage = request.storage_buffer && cached->output != request.storage_buffer &&
            (item.skin || request.storage_buffer != cached->storage_target) &&
            !(item.copy_vertex && request.storage_buffer == request.vertex_buffer);
        item.copy_readback = request.readback && (item.skin || !cached->readback_valid);
        has_skin |= item.skin;
        has_commands |= item.skin || item.copy_vertex || item.copy_storage || item.copy_readback;
        if (request.readback && !cached->readback) {
            cached->readback = make_buffer(request.vertices.size_bytes(), /*host_visible=*/true);
        }
    }

    if (release_mesh_inputs) release_mesh_inputs();
    if (has_commands) {
        HardwareExecutor stream;
        if (has_skin) {
            std::vector<Matrix> finals;
            finals.reserve(palette_size);
            for (const auto& batch : batches) finals.insert(finals.end(), batch.finals.begin(), batch.finals.end());
            impl_->upload_palette(finals);
            const auto palette_bytes = std::max<std::size_t>(finals.size(), 1u) * 16u * sizeof(float);
            GpuPerformance::record_upload(palette_bytes);
            stream << impl_->palette_upload.copyTo(impl_->palette, 0, 0, palette_bytes);
        }
        for (const auto& item : work) {
            const auto& request = *item.request;
            if (request.vertices.empty()) continue;
            auto& cached = *impl_->meshes.at(request.key);
            const auto bytes = request.vertices.size_bytes();
            if (item.skin) {
                cached.pose_valid = false;
                cached.readback_valid = false;
                GpuPerformance::record_work_items(cached.vertex_count);
                if (cached.pending_upload) {
                    const auto id_bytes = cached.ids.getElementCount() * cached.ids.getElementSize();
                    const auto weight_bytes = cached.weights.getElementCount() * cached.weights.getElementSize();
                    GpuPerformance::record_upload(bytes + id_bytes + weight_bytes);
                    stream << cached.upload_bind.copyTo(cached.bind, 0, 0, bytes);
                    stream << cached.upload_ids.copyTo(cached.ids, 0, 0, id_bytes);
                    stream << cached.upload_weights.copyTo(cached.weights, 0, 0, weight_bytes);
                }
                impl_->skin.pipeline.record(stream, cached.vertex_count, cached.bind, cached.ids,
                                            cached.weights, impl_->palette, cached.output,
                                            item.bone_count, item.palette_base);

                std::uint32_t count = (cached.vertex_count + kBoundsFanIn - 1u) / kBoundsFanIn;
                impl_->vertex_bounds.pipeline.record(stream, count, cached.output, cached.bounds[0],
                                                     cached.vertex_count);
                unsigned source = 0;
                while (count > 1u) {
                    const std::uint32_t output_count = (count + kBoundsFanIn - 1u) / kBoundsFanIn;
                    impl_->reduce.pipeline.record(stream, output_count, cached.bounds[source],
                                                  cached.bounds[1u - source], count);
                    source = 1u - source;
                    count = output_count;
                }
                GpuPerformance::record_readback(kBoundsFloats * sizeof(float));
                stream << cached.bounds[source].copyTo(cached.bounds_readback, 0, 0,
                                              kBoundsFloats * sizeof(float));
            }
            if (item.copy_vertex) {
                GpuPerformance::record_device_copy(bytes);
                stream << cached.output.copyTo(request.vertex_buffer, 0, 0, bytes);
            }
            if (item.copy_storage) {
                GpuPerformance::record_device_copy(bytes);
                stream << cached.output.copyTo(request.storage_buffer, 0, 0, bytes);
            }
            if (item.copy_readback) {
                GpuPerformance::record_readback(bytes);
                stream << cached.output.copyTo(cached.readback, 0, 0, bytes);
            }
        }

        // A throwing commit can have submitted a prefix of the command graph. From
        // this point a failure must propagate without reusing the same targets.
        impl_->completion_unknown = true;
        try {
            {
                GpuPerformance::OperationScope timing{GpuPerformance::Operation::Commit};
                stream.commit();
            }
            ++impl_->submissions;
            {
                GpuPerformance::OperationScope timing{GpuPerformance::Operation::Wait};
                stream.wait();
            }
            impl_->completion_unknown = false;
        } catch (const std::exception& error) {
            throw GpuSkinningCompletionError(std::string("GPU skinning completion could not be confirmed: ") + error.what());
        } catch (...) {
            throw GpuSkinningCompletionError("GPU skinning completion could not be confirmed");
        }
    }

    for (std::size_t i = 0; i < work.size(); ++i) {
        const auto& request = *work[i].request;
        if (request.vertices.empty()) continue;
        auto& cached = *impl_->meshes.at(request.key);
        cached.pending_upload = false;
        // Static staging is no longer needed once its first transfer completed.
        cached.upload_bind = {}; cached.upload_ids = {}; cached.upload_weights = {};
        if (work[i].skin && !cached.bounds_readback.copyToData(std::span(cached.reduced_bounds))) {
            throw std::runtime_error("GPU skinning bounds readback failed");
        }
        results[i].output = cached.output;
        results[i].pose_changed = work[i].skin;
        if (work[i].skin) {
            // An exported allocation can outlive this mesh cache or pipeline.
            static std::atomic<std::uint64_t> shared_revision{};
            cached.pose_revision = cached.shared_output ? shared_revision.fetch_add(1, std::memory_order_relaxed) + 1
                                                       : cached.pose_revision + 1;
        }
        results[i].pose_revision = cached.pose_revision;
        std::copy_n(cached.reduced_bounds.begin(), 3, results[i].min_xyz.begin());
        std::copy_n(cached.reduced_bounds.begin() + 3, 3, results[i].max_xyz.begin());
        if (request.readback) {
            results[i].vertices.resize(request.vertices.size_bytes());
            if (!cached.readback.copyToData(results[i].vertices)) {
                throw std::runtime_error("GPU skinning vertex readback failed");
            }
            cached.readback_valid = true;
        }
        if (work[i].skin) cached.finals.assign(work[i].finals.begin(), work[i].finals.end());
        cached.vertex_target = request.vertex_buffer;
        cached.storage_target = request.storage_buffer;
        cached.pose_valid = true;
    }
    return results;
}

std::uint64_t GpuSkinningPipeline::submission_count() const noexcept {
    return impl_->submissions;
}

void GpuSkinningPipeline::retain(std::span<const std::uint64_t> active_keys) {
    impl_->ensure_usable();
    const std::unordered_set<std::uint64_t> active(active_keys.begin(), active_keys.end());
    std::erase_if(impl_->meshes, [&](const auto& entry) { return !active.contains(entry.first); });
}

void GpuSkinningPipeline::reset() {
    impl_->ensure_usable();
    impl_->meshes.clear();
    impl_->palette = {}; impl_->palette_upload = {}; impl_->palette_capacity = 0;
}

}  // namespace Corona::Systems
