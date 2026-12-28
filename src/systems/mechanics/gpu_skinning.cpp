#include "gpu_skinning.h"
#include "gpu_performance.h"
#include "gpu_compute_pipeline.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <tuple>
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
    return host_visible ? HardwareBuffer(count, sizeof(float), usage, nullptr, /*useDedicated=*/false)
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
                    BindlessArray, Buffer<float>, Buffer<uint4>, uint, uint> pipeline;

    SkinKernel() {
        pipeline.compile("mechanics-skin", [](BufferVar<float> bind_vertices, BufferVar<uint> bone_ids,
                                             BufferVar<float> bone_weights, BufferVar<float> palette,
                                             BindlessArrayVar outputs, BufferVar<float> positions,
                                             BufferVar<uint4> tasks, Uint first, Uint width) {
            const Uint tid = dispatch_id();
            const Uint row = tid / width;
            const Uint vertex = tid - row * width;
            const Uint4 task = tasks.read(first + row, false);
            const Uint palette_base = task.x, bone_count = task.y, position_base = task.z;
            auto output = outputs.buffer_var<float4>(task.w);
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
            // Gather only positions for the batch-wide bounds reduction.
            // Normal, UV and render-target layout remain private per actor.
            Uint index = (position_base + vertex) * 3u;
            positions.write(index, ox, false);
            positions.write(index + 1u, oy, false);
            positions.write(index + 2u, oz, false);
            output.write(vertex * 2u, make_float4(ox, oy, oz, onx));
            output.write(vertex * 2u + 1u, make_float4(ony, onz, bind_vertices.read(vbase + 6u, false),
                                                      bind_vertices.read(vbase + 7u, false)));
        });
    }
};

// Each invocation reduces up to eight records, first from vertices and then
// from alternating bounds buffers. Only the final six floats are read back.
struct BoundsKernel {
    MechanicsKernel<Buffer<float>, Buffer<float>, uint, uint, uint, uint> pipeline;

    explicit BoundsKernel(bool vertices = false) {
        pipeline.compile(vertices ? "mechanics-vertex-bounds" : "mechanics-reduce-bounds",
                         [vertices](BufferVar<float> source, BufferVar<float> destination, Uint count,
                                    Uint src_base, Uint dst_base, Uint row_width) {
            Uint index = dispatch_id();
            // Each row belongs to one mesh. Never reduce a short tail
            // together with the first positions of the following actor.
            Uint row = index / row_width;
            Uint first = (index - row * row_width) * kBoundsFanIn;
            const auto stride = vertices ? 3u : kBoundsFloats;
            Uint a = (src_base + row * count + first) * stride;
            Uint out = (dst_base + index) * kBoundsFloats;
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

// Bind geometry is immutable. Requests for the same model and CPU spans
// may share it, while the palette, output, revisions and bounds stay private.
struct BindInputs {
    HardwareBuffer bind, ids, weights;
    HardwareBuffer upload_bind, upload_ids, upload_weights;

    static HardwareBuffer stage(std::span<const std::byte> bytes) {
        if (bytes.size() <= UINT32_MAX)
            return HardwareBuffer::upload(static_cast<std::uint32_t>(bytes.size()), bytes.data());
        // The byte-oriented staging API is limited to four GiB.
        auto buffer = make_buffer(bytes.size(), /*host_visible=*/true);
        write_buffer(buffer, bytes);
        return buffer;
    }

    explicit BindInputs(const GpuSkinningPipeline::Request& request) {
        const auto vertex_bytes = request.vertices.size_bytes();
        const auto influence_bytes = request.vertices.size() * 4u * sizeof(float);
        bind = make_buffer(vertex_bytes);
        ids = make_buffer(influence_bytes);
        weights = make_buffer(influence_bytes);
        std::vector<std::uint32_t> packed_ids(request.vertices.size() * 4u);
        std::vector<float> packed_weights(packed_ids.size());
        for (std::size_t v = 0; v < request.weights.size(); ++v) {
            const auto scaled = request.weights[v].scaled_weights();
            for (std::size_t influence = 0; influence < 4; ++influence) {
                packed_ids[v * 4u + influence] = static_cast<std::uint32_t>(request.weights[v].ids[influence]);
                packed_weights[v * 4u + influence] = scaled[influence];
            }
        }
        upload_bind = stage(std::as_bytes(request.vertices));
        upload_ids = stage(std::as_bytes(std::span(packed_ids)));
        upload_weights = stage(std::as_bytes(std::span(packed_weights)));
    }

    void record_upload(HardwareExecutor& stream) const {
        const auto bytes = bind.getElementCount() * bind.getElementSize();
        const auto influence_bytes = ids.getElementCount() * ids.getElementSize();
        GpuPerformance::record_upload(bytes + 2 * influence_bytes);
        stream << upload_bind.copyTo(bind, 0, 0, bytes);
        stream << upload_ids.copyTo(ids, 0, 0, influence_bytes);
        stream << upload_weights.copyTo(weights, 0, 0, influence_bytes);
    }
};

struct MeshCache {
    std::uint64_t revision{};
    const Resource::Vertex* source_vertices{};
    const Resource::BoneWeights* source_weights{};
    std::uint32_t vertex_count{};
    std::shared_ptr<BindInputs> inputs;
    HardwareBuffer output, readback;
    bool shared_output{};
    bool pose_valid{}, readback_valid{};
    std::uint64_t pose_revision{};
    std::shared_ptr<const std::vector<GpuSkinningPipeline::Matrix>> finals;
    std::array<float, kBoundsFloats> reduced_bounds{};
    HardwareBuffer vertex_target, storage_target;

    MeshCache(const GpuSkinningPipeline::Request& request, std::shared_ptr<BindInputs> shared)
        : revision(request.revision), source_vertices(request.vertices.data()),
          source_weights(request.weights.data()),
          vertex_count(static_cast<std::uint32_t>(request.vertices.size())), inputs(std::move(shared)) {
        bind_output(request);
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

struct GpuSkinningPipeline::Impl {
    SkinKernel skin;
    BoundsKernel vertex_bounds{true};
    BoundsKernel reduce;
    HardwareBuffer palette, palette_upload;
    std::size_t palette_capacity{};
    std::unordered_map<std::uint64_t, std::unique_ptr<MeshCache>> meshes;
    bool completion_unknown{};
    std::uint64_t submissions{};

    // Only the final six floats per changed pose leave the GPU. Scratch
    // is internal to a completed update_batch and independent of mesh keys.
    HardwareBuffer bounds[2], bounds_readback, skin_tasks;

    static void reserve_bounds(HardwareBuffer& buffer, std::size_t records, bool host = false) {
        if (!records || (buffer && buffer.getElementCount() >= records * kBoundsFloats)) return;
        buffer = make_buffer(records * kBoundsFloats * sizeof(float), host);
    }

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
        std::uint32_t result_index{}, dispatch{UINT32_MAX};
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

    // Only compare source spans alive in this batch. A pointer left over
    // from a retired key could already be reused by an unrelated allocation.
    using Source = std::tuple<std::uint64_t, std::uintptr_t, std::uintptr_t, std::size_t>;
    const auto source = [](const Request& r) -> Source {
        return {r.revision, reinterpret_cast<std::uintptr_t>(r.vertices.data()),
                reinterpret_cast<std::uintptr_t>(r.weights.data()), r.vertices.size()};
    };
    std::map<Source, std::shared_ptr<BindInputs>> inputs;
    bool has_skin = false, has_commands = false;
    // Accessories usually share an actor's previous and current palettes.
    // Compare each such pair once, even if a paused actor was republished.
    const std::vector<Matrix>* compared = nullptr;
    std::span<const Matrix> against;
    bool changed = false;
    for (auto& item : work) {
        const auto& request = *item.request;
        if (request.vertices.empty()) continue;
        auto& cached = impl_->meshes[request.key];
        if (!cached || !cached->matches(request)) {
            // A new actor can precede the resident copy in an ECS iteration.
            // Build this index only on a cache miss, never on pose-only ticks.
            if (inputs.empty()) {
                for (const auto& other : work) {
                    const auto& r = *other.request;
                    const auto it = impl_->meshes.find(r.key);
                    if (it != impl_->meshes.end() && it->second && it->second->matches(r))
                        inputs.try_emplace(source(r), it->second->inputs);
                }
            }
            auto& shared = inputs[source(request)];
            if (!shared) shared = std::make_shared<BindInputs>(request);
            cached = std::make_unique<MeshCache>(request, shared);
        } else {
            cached->bind_output(request);
        }
        item.skin = !request.reuse_unchanged || !cached->pose_valid;
        if (!item.skin) {
            if (compared != cached->finals.get() || against.data() != item.finals.data() ||
                against.size() != item.finals.size()) {
                compared = cached->finals.get();
                against = item.finals;
                changed = !std::equal(against.begin(), against.end(), compared->begin(), compared->end());
            }
            item.skin = changed;
        }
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
    // Group equal first-stage widths. Memory and dispatch work scale with
    // the changed vertices, including batches of heterogeneous accessories.
    struct Rows {
        std::uint32_t base[2]{}, first_result{}, size{};
    };
    struct SkinDispatch {
        BindlessArray outputs;
        std::vector<uint4> tasks;
        std::uint32_t first{};
    };
    std::map<std::uint32_t, Rows> groups;
    std::vector<std::array<float, kBoundsFloats>> reduced;
    if (has_commands) {
        HardwareExecutor stream;
        std::vector<SkinDispatch> dispatches;
        if (has_skin) {
            std::vector<Matrix> finals;
            std::size_t previous_base = SIZE_MAX;
            std::uint32_t base = 0;
            for (auto& item : work) {
                if (!item.skin) continue;
                if (item.bone_count && previous_base != item.palette_base) {
                    previous_base = item.palette_base;
                    base = static_cast<std::uint32_t>(finals.size());
                    finals.insert(finals.end(), item.finals.begin(), item.finals.end());
                }
                item.palette_base = item.bone_count ? base : 0u;
                const auto width = static_cast<std::uint32_t>(item.request->vertices.size());
                item.result_index = groups[width].size++;
            }
            std::size_t records[2]{}, results_count = 0;
            for (auto& [width, rows] : groups) {
                rows.base[0] = static_cast<std::uint32_t>(records[0]);
                rows.base[1] = static_cast<std::uint32_t>(records[1]);
                rows.first_result = static_cast<std::uint32_t>(results_count);
                // Scratch 0 starts with xyz triples. Its later passes hold
                // six-float bounds, at most one per 8x8 input vertices.
                records[0] += (std::size_t(width) * rows.size + 1) / 2;
                records[1] += std::size_t((width + kBoundsFanIn - 1u) / kBoundsFanIn) * rows.size;
                results_count += rows.size;
                if (std::max(records[0], records[1]) > UINT32_MAX / kBoundsFloats)
                    throw std::length_error("GPU skinning bounds exceed uint32 indexing");
            }
            if (results_count > UINT32_MAX / sizeof(uint4))
                throw std::length_error("GPU skinning job table exceeds uint32 indexing");
            // Reduction needs equal lengths. Skinning also needs identical
            // bind inputs. Each dispatch references only its own destinations.
            // Hoisting a write next to an earlier actor is safe unless that
            // allocation was already used (including as a copy destination).
            std::unordered_map<const BindInputs*, std::uint32_t> open;
            std::vector<const HardwareBuffer*> used;
            for (auto& item : work) {
                const auto& request = *item.request;
                if (request.vertices.empty()) continue;
                const auto& cached = *impl_->meshes.at(request.key);
                // Bound alias checks even for a very large crowd. Requests
                // without exclusive targets retain their original ordering.
                if (!request.reuse_unchanged || used.size() >= 256 ||
                    (item.skin && std::any_of(used.begin(), used.end(),
                        [&](auto target) { return *target == cached.output; }))) {
                    open.clear();
                    used.clear();
                }
                if (item.skin) {
                    const auto& rows = groups.at(cached.vertex_count);
                    const auto position = 2u * rows.base[0] + cached.vertex_count * item.result_index;
                    item.result_index += rows.first_result;
                    const auto [it, first] = open.try_emplace(cached.inputs.get(),
                                                             static_cast<std::uint32_t>(dispatches.size()));
                    if (first) {
                        item.dispatch = it->second;
                        dispatches.emplace_back();
                    }
                    auto& run = dispatches[it->second];
                    const auto slot = static_cast<uint32_t>(run.outputs.emplace(cached.output));
                    run.tasks.push_back(make_uint4(item.palette_base, item.bone_count, position, slot));
                }
                if (!request.reuse_unchanged) open.clear();
                if (open.empty()) continue;
                used.push_back(&cached.output);
                if (item.copy_vertex) used.push_back(&request.vertex_buffer);
                if (item.copy_storage) used.push_back(&request.storage_buffer);
            }
            std::vector<uint4> tasks;
            tasks.reserve(results_count);
            for (auto& run : dispatches) {
                run.first = static_cast<std::uint32_t>(tasks.size());
                tasks.insert(tasks.end(), run.tasks.begin(), run.tasks.end());
            }
            if (!impl_->skin_tasks || impl_->skin_tasks.getElementCount() < tasks.size())
                impl_->skin_tasks = HardwareBuffer(static_cast<uint32_t>(tasks.size()), sizeof(uint4),
                                                   HardwareBuffer::Usage::StorageBuffer, nullptr, false);
            write_buffer(impl_->skin_tasks, std::as_bytes(std::span(tasks)));
            GpuPerformance::record_upload(tasks.size() * sizeof(uint4));
            Impl::reserve_bounds(impl_->bounds[0], records[0]);
            Impl::reserve_bounds(impl_->bounds[1], records[1]);
            Impl::reserve_bounds(impl_->bounds_readback, results_count, true);
            reduced.resize(results_count);
            impl_->upload_palette(finals);
            const auto palette_bytes = std::max<std::size_t>(finals.size(), 1u) * 16u * sizeof(float);
            GpuPerformance::record_upload(palette_bytes);
            stream << impl_->palette_upload.copyTo(impl_->palette, 0, 0, palette_bytes);
        }
        std::unordered_set<const BindInputs*> uploads;
        for (const auto& item : work) {
            const auto& request = *item.request;
            if (request.vertices.empty()) continue;
            auto& cached = *impl_->meshes.at(request.key);
            const auto bytes = request.vertices.size_bytes();
            if (item.skin) {
                cached.pose_valid = false;
                cached.readback_valid = false;
                GpuPerformance::record_work_items(cached.vertex_count);
                const auto& shared = *cached.inputs;
                if (shared.upload_bind && uploads.insert(&shared).second) shared.record_upload(stream);
                if (item.dispatch != UINT32_MAX) {
                    const auto& run = dispatches[item.dispatch];
                    const auto count = cached.vertex_count * run.outputs.buffer_num();
                    impl_->skin.pipeline.record(stream, count, shared.bind, shared.ids, shared.weights, impl_->palette,
                                                run.outputs, impl_->bounds[0], impl_->skin_tasks,
                                                run.first, cached.vertex_count);
                }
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

        for (const auto& [width, rows] : groups) {
            auto count = (width + kBoundsFanIn - 1u) / kBoundsFanIn;
            impl_->vertex_bounds.pipeline.record(stream, count * rows.size, impl_->bounds[0], impl_->bounds[1],
                                                width, 2u * rows.base[0], rows.base[1], count);
            unsigned src = 1;
            while (count > 1u) {
                const auto dst = 1u - src;
                const auto output_count = (count + kBoundsFanIn - 1u) / kBoundsFanIn;
                impl_->reduce.pipeline.record(stream, output_count * rows.size, impl_->bounds[src], impl_->bounds[dst],
                                              count, rows.base[src], rows.base[dst], output_count);
                src = dst;
                count = output_count;
            }
            constexpr auto bytes = kBoundsFloats * sizeof(float);
            GpuPerformance::record_readback(rows.size * bytes);
            stream << impl_->bounds[src].copyTo(impl_->bounds_readback, rows.base[src] * bytes,
                                                rows.first_result * bytes, rows.size * bytes);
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

    if (!reduced.empty() && !impl_->bounds_readback.copyToData(reduced.data(), reduced.size() * sizeof(reduced.front())))
        throw std::runtime_error("GPU skinning bounds readback failed");
    std::shared_ptr<const std::vector<Matrix>> snapshot;
    std::span<const Matrix> snapshot_source;
    for (std::size_t i = 0; i < work.size(); ++i) {
        const auto& request = *work[i].request;
        if (request.vertices.empty()) continue;
        auto& cached = *impl_->meshes.at(request.key);
        // Clear staging only after a confirmed submission. A pre-submit
        // failure must leave all pending transfers retryable.
        if (work[i].skin && cached.inputs->upload_bind) {
            cached.inputs->upload_bind = {};
            cached.inputs->upload_ids = {};
            cached.inputs->upload_weights = {};
        }
        if (work[i].skin) cached.reduced_bounds = reduced[work[i].result_index];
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
        if (work[i].skin) {
            const auto matrices = work[i].finals;
            if (!snapshot || matrices.data() != snapshot_source.data() || matrices.size() != snapshot_source.size()) {
                snapshot = std::make_shared<const std::vector<Matrix>>(matrices.begin(), matrices.end());
                snapshot_source = matrices;
            }
            cached.finals = snapshot;
        }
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
    impl_->bounds[0] = {}; impl_->bounds[1] = {}; impl_->bounds_readback = {};
    impl_->skin_tasks = {};
    impl_->palette = {}; impl_->palette_upload = {}; impl_->palette_capacity = 0;
}

}  // namespace Corona::Systems
