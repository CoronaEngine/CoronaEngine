#include "gpu_collision.h"
#include "gpu_performance.h"
#include "gpu_compute_pipeline.h"

#include <concurrency/thread_pool.h>
#include <core/gpu.h>

#include <algorithm>
#include <cmath>
#include <exception>
#include <limits>
#include <map>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

#include "gpu_collision_math.h"
#include "mechanics_internal.h"

namespace Corona::Systems {
namespace {
namespace M = GpuCollisionMath;
using ocarina::abs;
using ocarina::Bool;
using ocarina::BufferVar;
using ocarina::cos;
using ocarina::dispatch_id;
using ocarina::Float;
using ocarina::Float4;
using ocarina::max;
using ocarina::min;
using ocarina::sin;
using ocarina::sqrt;
using ocarina::Uint;
using Floats = ocarina::Buffer<float>;
using UInts = ocarina::Buffer<std::uint32_t>;

constexpr std::uint32_t threads = 64, fan = 8, record_size = 12, node_size = 14, bounds_size = 7;
constexpr std::uint32_t max_items = threads * 65535u;
constexpr std::uint32_t contact_page_size = 65536;
constexpr std::uint32_t surface_walkers = 1024;
// Slang diagnoses the rounded decimal spelling of FLT_MAX as overflow. Half
// that value is a finite sentinel with ample range for engine coordinates.
constexpr float huge = std::numeric_limits<float>::max() * 0.5f;

HardwareBuffer buffer(std::size_t words, bool host_visible = false) {
    if (words > UINT32_MAX) throw std::length_error("GPU word count exceeds Horizon's limit");
    const auto count = static_cast<uint32_t>(std::max<std::size_t>(words, 1));
    constexpr auto usage = HardwareBuffer::Usage::StorageBuffer;
    return host_visible ? HardwareBuffer(count, sizeof(uint32_t), usage)
                        : HardwareBuffer::deviceLocal(count, sizeof(uint32_t), usage);
}
template <class T>
HardwareBuffer upload(std::span<const T> data) {
    auto b = buffer(data.size_bytes() / 4, /*host_visible=*/true);
    if (!data.empty() && !b.copyFromData(data.data(), data.size_bytes())) throw std::runtime_error("GPU collision upload failed");
    return b;
}
template <class T>
HardwareBuffer upload(const std::vector<T>& data) { return upload(std::span<const T>(data)); }

M::Vec3 load3(const BufferVar<float>& data, const Uint& base) {
    return {data.read(base, false), data.read(base + 1u, false), data.read(base + 2u, false)};
}

// GPU skinning, collision snapshots and point queries all use column-major
// transforms. The fourth column translates positions but never velocities.
ocarina::float4 column(const GpuCollisionPipeline::Matrix& matrix, std::size_t base) {
    return ocarina::make_float4(matrix[base], matrix[base + 1], matrix[base + 2], matrix[base + 3]);
}
M::Vec3 transform_vector(const M::Vec3& p, const Float4& x, const Float4& y, const Float4& z) {
    return {x.x * p.x + y.x * p.y + z.x * p.z,
            x.y * p.x + y.y * p.y + z.y * p.z,
            x.z * p.x + y.z * p.y + z.z * p.z};
}

// Both importing a skin segment and preparing world vertices use the same EDSL
// shader. Only positions are required by collision; raster normals/UV stay in
// the original skin output.
struct TransformKernel {
    MechanicsKernel<Floats, Floats,
                    std::uint32_t, std::uint32_t, std::uint32_t,
                    ocarina::float4, ocarina::float4, ocarina::float4, ocarina::float4> pipeline;

    TransformKernel() {
        pipeline.compile("mechanics-transform", [](
            BufferVar<float> source, BufferVar<float> destination,
            Uint count, Uint base, Uint source_stride,
            Float4 x, Float4 y, Float4 z, Float4 translation) {
            Uint v;
            v = dispatch_id();
            $if (v < count) {
                auto p = load3(source, v * source_stride);
                auto w = transform_vector(p, x, y, z);
                w.x += translation.x;
                w.y += translation.y;
                w.z += translation.z;
                Uint o;
                // Skin input has position/normal/UV, but every collision pose
                // stores only positions (including history and IK snapshots).
                o = (v + base) * 3u;
                destination.write(o, w.x, false);
                destination.write(o + 1u, w.y, false);
                destination.write(o + 2u, w.z, false);
            }
        });
    }

    void record(auto& stream, std::uint32_t count, const HardwareBuffer& source, const HardwareBuffer& destination,
                std::uint32_t base, std::uint32_t stride, const GpuCollisionPipeline::Matrix& matrix) {
        pipeline.record(stream, count, source, destination, count, base, stride,
                        column(matrix, 0), column(matrix, 4), column(matrix, 8), column(matrix, 12));
    }
};

// Each row has one packed skin input and a separate actor's collision
// positions. A segment's transform and placement are shared across rows.
struct SkinSegmentKernel {
    MechanicsKernel<ocarina::BindlessArray, std::uint32_t, std::uint32_t,
                    ocarina::float4, ocarina::float4, ocarina::float4, ocarina::float4> pipeline;
    SkinSegmentKernel() {
        pipeline.compile("mechanics-skin-segments", [](
            ocarina::BindlessArrayVar buffers, Uint width, Uint base,
            Float4 x, Float4 y, Float4 z, Float4 translation) {
            const Uint tid = dispatch_id();
            const Uint row = tid / width;
            const Uint v = tid - row * width;
            auto source = buffers.buffer_var<ocarina::float4>(row * 2u);
            auto destination = buffers.buffer_var<float>(row * 2u + 1u);
            const Float4 p = source.read(v * 2u);
            const auto w = transform_vector({p.x, p.y, p.z}, x, y, z);
            const Uint o = (v + base) * 3u;
            destination.write(o, w.x + translation.x);
            destination.write(o + 1u, w.y + translation.y);
            destination.write(o + 2u, w.z + translation.z);
        });
    }
};

// Metadata per node: leaf begin/count, DFS escape, first child, is_leaf,
// child_count, eight explicit direct child indices. Refit deepest level first.
struct RefitKernel {
    MechanicsKernel<Floats, Floats,
                    UInts, UInts, UInts, UInts,
                    std::uint32_t, std::uint32_t> pipeline;

    RefitKernel() {
        pipeline.compile("mechanics-refit", [](
            BufferVar<float> vertices, BufferVar<float> bounds,
            BufferVar<std::uint32_t> indices, BufferVar<std::uint32_t> nodes, BufferVar<std::uint32_t> leaves, BufferVar<std::uint32_t> order,
            Uint offset, Uint count) {
            Uint lane;
            lane = dispatch_id();
            $if (lane < count) {
                Uint node, meta;
                node = order.read(offset + lane, false);
                meta = node * node_size;
                std::array<Float, 3> lo, hi;
                Float ground_uncertain;
                ground_uncertain = 0.0f;
                for (int a = 0; a < 3; ++a) {
                    lo[a] = huge;
                    hi[a] = -huge;
                }
                $if (nodes.read(meta + 4u, false) == 1u) {
                    Uint k, end;
                    k = nodes.read(meta, false);
                    end = k + nodes.read(meta + 1u, false);
                    $while (k < end) {
                        Uint tri;
                        tri = leaves.read(k, false) * 3u;
                        std::array<M::Vec3, 3> p;
                        for (std::uint32_t c = 0; c < 3; ++c) {
                            Uint v;
                            v = indices.read(tri + c, false) * 3u;
                            p[c] = load3(vertices, v);
                            for (std::uint32_t a = 0; a < 3; ++a) {
                                Float x;
                                x = vertices.read(v + a, false);
                                lo[a] = min(lo[a], x);
                                hi[a] = max(hi[a], x);
                            }
                        }
                        // Preserve the existing float ground predicate. Its
                        // dot-product barycentrics can accept points beyond
                        // the geometric slop for ill-conditioned XZ triangles.
                        // Those leaves (and their ancestors) must not be pruned.
                        auto e1 = M::sub(p[1], p[0]);
                        auto e2 = M::sub(p[2], p[0]);
                        Float d00, d01, d11, product, correlation;
                        d00 = e2.x * e2.x + e2.z * e2.z;
                        d01 = e2.x * e1.x + e2.z * e1.z;
                        d11 = e1.x * e1.x + e1.z * e1.z;
                        product = d00 * d11;
                        correlation = d01 * d01;
                        $if (abs(product - correlation) <= .01f * (product + correlation)) { ground_uncertain = 1.0f; }
                        k = k + 1u;
                    }
                }
                $else {
                    for (std::uint32_t c = 0; c < 8; ++c) {
                        $if (c < nodes.read(meta + 5u, false)) {
                            Uint child;
                            child = nodes.read(meta + c + 6u, false) * bounds_size;
                            ground_uncertain = max(ground_uncertain, bounds.read(child + 6u, false));
                            for (std::uint32_t a = 0; a < 3; ++a) {
                                Float l, h;
                                l = bounds.read(child + a, false);
                                h = bounds.read(child + a + 3u, false);
                                lo[a] = min(lo[a], l);
                                hi[a] = max(hi[a], h);
                            }
                        }
                    }
                }
                for (std::uint32_t a = 0; a < 3; ++a) {
                    bounds.write(node * bounds_size + a, lo[a], false);
                    bounds.write(node * bounds_size + a + 3u, hi[a], false);
                }
                bounds.write(node * bounds_size + 6u, ground_uncertain, false);
            }
        });
    }
};

struct ContactKernel {
    MechanicsKernel<Floats, Floats, Floats, Floats,
                    UInts, UInts, UInts, UInts,
                    std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
                    float> pipeline;

    ContactKernel() {
        pipeline.compile("mechanics-contact", [](
            BufferVar<float> va, BufferVar<float> vb, BufferVar<float> bounds, BufferVar<float> output,
            BufferVar<std::uint32_t> ia, BufferVar<std::uint32_t> ib, BufferVar<std::uint32_t> nodes, BufferVar<std::uint32_t> leaves,
            Uint count, Uint first, Uint node_count, Uint reverse,
            Float threshold) {
            Uint lane, ta;
            lane = dispatch_id();
            ta = first + lane;
            $if (lane < count) {
                std::array<M::Vec3, 3> a;
                for (std::uint32_t c = 0; c < 3; ++c) a[c] = load3(va, ia.read(ta * 3u + c, false) * 3u);
                std::array<Float, 3> lo, hi;
                lo[0] = min(min(a[0].x, a[1].x), a[2].x);
                hi[0] = max(max(a[0].x, a[1].x), a[2].x);
                lo[1] = min(min(a[0].y, a[1].y), a[2].y);
                hi[1] = max(max(a[0].y, a[1].y), a[2].y);
                lo[2] = min(min(a[0].z, a[1].z), a[2].z);
                hi[2] = max(max(a[0].z, a[1].z), a[2].z);
                Float depth, nx, ny, nz, sx, sy, sz, hits, best_b;
                depth = -threshold;
                nx = 0.0f;
                ny = 1.0f;
                nz = 0.0f;
                sx = 0.0f;
                sy = 0.0f;
                sz = 0.0f;
                hits = 0.0f;
                best_b = -1.0f;
                Uint node;
                node = 0u;
                $while (node < node_count) {
                    Bool overlap;
                    overlap = true;
                    for (std::uint32_t axis = 0; axis < 3; ++axis) {
                        $if ((lo[axis] - threshold > bounds.read(node * bounds_size + axis + 3u, false)) ||
                            (bounds.read(node * bounds_size + axis, false) - threshold > hi[axis])) { overlap = false; }
                    }
                    Uint meta;
                    meta = node * node_size;
                    $if (overlap) {
                        $if (nodes.read(meta + 4u, false) == 1u) {
                            Uint k, end;
                            k = nodes.read(meta, false);
                            end = k + nodes.read(meta + 1u, false);
                            $while (k < end) {
                                Uint tb;
                                tb = leaves.read(k, false);
                                std::array<M::Vec3, 3> b;
                                for (std::uint32_t c = 0; c < 3; ++c) b[c] = load3(vb, ib.read(tb * 3u + c, false) * 3u);
                                Bool triangle_overlap;
                                triangle_overlap =
                                    (min(min(b[0].x,b[1].x),b[2].x) <= hi[0]+threshold) &&
                                    (max(max(b[0].x,b[1].x),b[2].x) >= lo[0]-threshold) &&
                                    (min(min(b[0].y,b[1].y),b[2].y) <= hi[1]+threshold) &&
                                    (max(max(b[0].y,b[1].y),b[2].y) >= lo[1]-threshold) &&
                                    (min(min(b[0].z,b[1].z),b[2].z) <= hi[2]+threshold) &&
                                    (max(max(b[0].z,b[1].z),b[2].z) >= lo[2]-threshold);
                                $if (triangle_overlap) {
                                    M::Contact contact;
                                    M::triangle_contact(a, b, threshold, contact);
                                    Float contact_count, tbf;
                                    contact_count = ocarina::cast<float>(contact.count);
                                    tbf = ocarina::cast<float>(tb);
                                    $if ((contact.count > 0u) && (contact.depth > 0.0f - threshold) && ((best_b < 0.0f) || (contact.depth > depth) || ((contact.depth == depth) && (tbf < best_b)))) {
                                        hits = contact_count;
                                        sx = contact.sx; sy = contact.sy; sz = contact.sz;
                                        depth = contact.depth;
                                        nx = contact.nx;
                                        ny = contact.ny;
                                        nz = contact.nz;
                                        best_b = tbf;
                                    }
                                }
                                k = k + 1u;
                            }
                            node = nodes.read(meta + 2u, false);
                        }
                        $else { node = nodes.read(meta + 3u, false); }
                    }
                    $else { node = nodes.read(meta + 2u, false); }
                }
                $if (reverse != 0u) { nx = -nx; ny = -ny; nz = -nz; }
                Uint o;
                o = lane * record_size;
                output.write(o, depth, false);
                output.write(o + 1u, nx, false);
                output.write(o + 2u, ny, false);
                output.write(o + 3u, nz, false);
                output.write(o + 4u, sx, false);
                output.write(o + 5u, sy, false);
                output.write(o + 6u, sz, false);
                output.write(o + 7u, hits, false);
                Float taf;
                taf = ocarina::cast<float>(ta);
                output.write(o + 8u, taf, false);
                output.write(o + 9u, best_b, false);
                $if (reverse != 0u) {
                    output.write(o + 8u, best_b, false);
                    output.write(o + 9u, taf, false);
                }
                output.write(o + 10u, 0.0f, false);
                output.write(o + 11u, 0.0f, false);
            }
        });
    }
};

void merge_contact_record(std::array<Float, record_size>& r, std::array<Float, record_size>& s) {
    // Average only one coherent contact patch. Points
    // with another normal/depth cannot share its impulse.
    $if ((s[7] > 0.0f) && (r[7] > 0.0f) &&
        (s[11] == r[11]) &&
        (abs(s[0] - r[0]) < 1e-5f) &&
        (s[1] * r[1] + s[2] * r[2] + s[3] * r[3] > 0.999f)) {
        for (int i = 4; i < 8; ++i) r[i] = r[i] + s[i];
    } $else {
        // Equal-depth face interiors take precedence
        // over duplicated edge/vertex samples and the
        // intersection witness. Their area-weighted
        // centroid avoids artificial torque on flat supports.
        $if ((s[7] > 0.0f) && ((r[7] == 0.0f) || (s[0] > r[0] + 1e-5f) ||
            ((abs(s[0] - r[0]) < 1e-5f) && ((s[11] > r[11]) || ((s[11] == r[11]) &&
            ((s[10] > r[10]) || ((s[10] == r[10]) && ((s[8] < r[8]) || ((s[8] == r[8]) && (s[9] < r[9])))))))))) {
            for (int i = 0; i < record_size; ++i) r[i] = s[i];
        }
    }
}

// Signed distances are evaluated against the current deformed triangles, not
// a bind-pose SDF or an AABB proxy. The exact triangle intersection pass remains
// active for edge crossings which do not contain a sampled surface feature.
struct SurfaceContactKernel {
    MechanicsKernel<Floats, Floats, Floats,
                    Floats, Floats,
                    UInts, UInts,
                    UInts, UInts,
                    UInts, UInts,
                    std::uint32_t, std::uint32_t, std::uint32_t,
                    std::uint32_t, std::uint32_t, std::uint32_t,
                    float, float, float> pipeline;

    SurfaceContactKernel() {
        pipeline.compile("mechanics-surface-contact", [](
            BufferVar<float> source, BufferVar<float> target, BufferVar<float> bounds,
            BufferVar<float> source_bounds, BufferVar<float> output,
            BufferVar<std::uint32_t> source_indices, BufferVar<std::uint32_t> target_indices,
            BufferVar<std::uint32_t> source_nodes, BufferVar<std::uint32_t> source_leaves,
            BufferVar<std::uint32_t> nodes, BufferVar<std::uint32_t> leaves,
            Uint count, Uint node_count, Uint source_node_count,
            Uint closed, Uint source_closed, Uint reverse,
            Float threshold, Float winding, Float source_winding) {
            Uint lane;
            lane = dispatch_id();
            $if (lane < count) {
                // Traverse only source leaves overlapping the target root. Each
                // walker processes a disjoint stride of actual triangle features;
                // there is no candidate cap and no full-map feature scratch.
                std::array<Float, record_size> accumulated;
                for (auto& value : accumulated) value = 0.0f;
                accumulated[0] = 0.0f-threshold;
                accumulated[8] = -1.0f; accumulated[9] = -1.0f;
                Uint source_node;
                source_node = 0u;
                $while (source_node < source_node_count) {
                    Bool overlap;
                    overlap = true;
                    for (std::uint32_t axis=0;axis<3;++axis) {
                        $if ((source_bounds.read(source_node*bounds_size+axis, false) > bounds.read(axis+3u, false)+threshold) ||
                            (source_bounds.read(source_node*bounds_size+axis+3u, false) < bounds.read(axis, false)-threshold)) { overlap = false; }
                    }
                    Uint source_meta;
                    source_meta = source_node*node_size;
                    $if (overlap) {
                        $if (source_nodes.read(source_meta+4u, false) == 1u) {
                            Uint sample, sample_end, sample_begin;
                            sample_begin = source_nodes.read(source_meta, false)*7u;
                            // Keep a global lane assignment across leaves. A
                            // leaf-local stride concentrates all work in the
                            // first few warps when most leaves are small.
                            sample = sample_begin + (lane + count - sample_begin % count) % count;
                            sample_end = (source_nodes.read(source_meta, false)+source_nodes.read(source_meta+1u, false))*7u;
                            $while (sample < sample_end) {
                                Uint tri, feature;
                                tri = source_leaves.read(sample/7u, false); feature = sample%7u;
                                std::array<M::Vec3, 3> a;
                                for (std::uint32_t i = 0; i < 3; ++i)
                                    a[i] = load3(source, source_indices.read(tri * 3u + i, false) * 3u);
                                M::Vec3 p;
                                p = M::mul(M::add(M::add(a[0], a[1]), a[2]), Float(1.0f / 3.0f));
                                for (std::uint32_t i = 0; i < 3; ++i) {
                                    $if (feature == i) { p = a[i]; }
                                    $if (feature == i + 3u) { p = M::mul(M::add(a[i], a[(i + 1u) % 3u]), 0.5f); }
                                }
                                M::Vec3 center_delta;
                                center_delta.x = (bounds.read(0u, false) + bounds.read(3u, false) - source_bounds.read(0u, false) - source_bounds.read(3u, false)) * 0.5f;
                                center_delta.y = (bounds.read(1u, false) + bounds.read(4u, false) - source_bounds.read(1u, false) - source_bounds.read(4u, false)) * 0.5f;
                                center_delta.z = (bounds.read(2u, false) + bounds.read(5u, false) - source_bounds.read(2u, false) - source_bounds.read(5u, false)) * 0.5f;
                                Float best, best_tri, best_preference;
                                Bool can_be_inside;
                                can_be_inside = closed != 0u &&
                                    (p.x >= bounds.read(0u, false)) && (p.x <= bounds.read(3u, false)) &&
                                    (p.y >= bounds.read(1u, false)) && (p.y <= bounds.read(4u, false)) &&
                                    (p.z >= bounds.read(2u, false)) && (p.z <= bounds.read(5u, false));
                                best = threshold*threshold; best_tri = -1.0f; best_preference = -huge;
                                $if (can_be_inside) { best = huge; }
                                M::Vec3 closest, face;
                                closest = p; face.x = 0.0f; face.y = 1.0f; face.z = 0.0f;
                                Uint node, crossings;
                                node = 0u; crossings = 0u;
                                $while (node < node_count) {
                                    std::array<Float, 3> pos;
                                    pos[0] = p.x; pos[1] = p.y; pos[2] = p.z;
                                    Float box_distance, enter, leave;
                                    box_distance = 0.0f; enter = 0.0f; leave = huge;
                                    constexpr std::array<float, 3> direction{1.0f, 0.37139067f, 0.52917331f};
                                    for (std::uint32_t i = 0; i < 3; ++i) {
                                        Float low, high, delta;
                                        low = bounds.read(node * bounds_size + i, false);
                                        high = bounds.read(node * bounds_size + i + 3u, false);
                                        delta = max(0.0f, max(low - pos[i], pos[i] - high));
                                        box_distance = box_distance + delta * delta;
                                        enter = max(enter, (low - pos[i]) / Float(direction[i]));
                                        leave = min(leave, (high - pos[i]) / Float(direction[i]));
                                    }
                                    Uint meta;
                                    meta = node * node_size;
                                    $if ((box_distance <= best) || (can_be_inside && (leave >= enter))) {
                                        $if (nodes.read(meta + 4u, false) == 1u) {
                                            Uint k, end;
                                            k = nodes.read(meta, false); end = k + nodes.read(meta + 1u, false);
                                            $while (k < end) {
                                                Uint other;
                                                other = leaves.read(k, false);
                                                std::array<M::Vec3, 3> b;
                                                for (std::uint32_t i = 0; i < 3; ++i)
                                                    b[i] = load3(target, target_indices.read(other * 3u + i, false) * 3u);
                                                const auto q = M::closest_triangle_point(p, b);
                                                const auto normal = M::mul(M::normalize_safe(M::cross(M::sub(b[1], b[0]), M::sub(b[2], b[0]))), winding);
                                                Float distance, other_float, preference;
                                                distance = M::dot(M::sub(p, q), M::sub(p, q)); other_float = ocarina::cast<float>(other);
                                                preference = 0.0f - M::dot(normal, center_delta);
                                                $if ((distance < best) || ((distance == best) && ((preference > best_preference) ||
                                                    ((preference == best_preference) && (other_float < best_tri))))) {
                                                    best = distance; closest = q; best_tri = other_float;
                                                    face = normal; best_preference = preference;
                                                }
                                                $if (can_be_inside) { crossings = crossings + M::ray_crossing(p, b); }
                                                k = k + 1u;
                                            }
                                            node = nodes.read(meta + 2u, false);
                                        } $else { node = nodes.read(meta + 3u, false); }
                                    } $else { node = nodes.read(meta + 2u, false); }
                                }
                                Float distance, depth, hit;
                                distance = sqrt(best); depth = 0.0f - distance; hit = 0.0f;
                                M::Vec3 normal, point;
                                normal = M::mul(face, -1.0f);
                                point = M::mul(M::add(p, closest), 0.5f);
                                $if (distance > 1e-7f) {
                                    normal = M::mul(M::sub(closest, p), 1.0f / distance);
                                    $if ((crossings & 1u) != 0u) {
                                        depth = distance; normal = M::mul(normal, -1.0f);
                                    }
                                }
                                // Coincident closed surfaces have zero distance everywhere.
                                // Matching outward faces at a face-interior sample indicate
                                // overlapping interiors; give recovery a bounded initial step.
                                const auto source_normal = M::mul(M::normalize_safe(M::cross(M::sub(a[1], a[0]), M::sub(a[2], a[0]))), source_winding);
                                $if ((closed != 0u) && (source_closed != 0u) && (feature == 6u) &&
                                    (distance <= 1e-7f) && (M::dot(source_normal, face) > 0.999f)) { depth = threshold; }
                                Float preference;
                                preference = M::dot(normal, center_delta);
                                $if ((best_tri >= 0.0f) && (depth >= 0.0f - threshold)) { hit = 1.0f; }
                                $if (reverse != 0u) { normal = M::mul(normal, -1.0f); }
                                Float priority, weight;
                                priority = 1.0f; weight = hit;
                                $if (feature == 6u) {
                                    priority = 2.0f;
                                    weight = hit * M::length(M::cross(M::sub(a[1], a[0]), M::sub(a[2], a[0]))) * 0.5f;
                                }
                                std::array<Float, record_size> candidate;
                                candidate[0] = depth;
                                candidate[1] = normal.x; candidate[2] = normal.y; candidate[3] = normal.z;
                                candidate[4] = point.x * weight; candidate[5] = point.y * weight; candidate[6] = point.z * weight;
                                candidate[7] = weight;
                                Float ta, tb;
                                ta = ocarina::cast<float>(tri); tb = best_tri;
                                $if (reverse != 0u) { ta = best_tri; tb = ocarina::cast<float>(tri); }
                                candidate[8] = ta; candidate[9] = tb;
                                candidate[10] = preference; candidate[11] = priority;
                                merge_contact_record(accumulated, candidate);
                                sample = sample + count;
                            }
                            source_node = source_nodes.read(source_meta+2u, false);
                        } $else { source_node = source_nodes.read(source_meta+3u, false); }
                    } $else { source_node = source_nodes.read(source_meta+2u, false); }
                }
                for (std::uint32_t i=0;i<record_size;++i)
                    output.write(lane*record_size+i, accumulated[i], false);
            }
        });
    }
};

// One fixed-size record per vertex. Minimum world height and the closest local
// vertex are reduced independently, preserving exact floor geometry and the
// existing nearest-vertex approximation for animation surface velocity.
struct VertexKernel {
    MechanicsKernel<Floats, Floats, Floats, Floats,
                    std::uint32_t,
                    float, float, float, float,
                    ocarina::float4, ocarina::float4, ocarina::float4> pipeline;

    VertexKernel() {
        pipeline.compile("mechanics-vertex", [](
            BufferVar<float> local, BufferVar<float> previous, BufferVar<float> world, BufferVar<float> output,
            Uint count,
            Float px, Float py, Float pz, Float inverse_dt,
            Float4 x, Float4 y, Float4 z) {
            Uint v;
            v = dispatch_id();
            $if (v < count) {
                auto p = load3(local, v * 3u);
                auto old = load3(previous, v * 3u);
                auto w = load3(world, v * 3u);
                auto delta = M::sub(p, old);
                auto velocity = transform_vector(delta, x, y, z);
                Float dx, dy, dz, d2, vf;
                dx = p.x - px;
                dy = p.y - py;
                dz = p.z - pz;
                d2 = dx * dx + dy * dy + dz * dz;
                vf = ocarina::cast<float>(v);
                Uint o;
                o = v * record_size;
                output.write(o, w.y, false);
                output.write(o + 1u, w.x, false);
                output.write(o + 2u, w.z, false);
                output.write(o + 3u, vf, false);
                output.write(o + 4u, d2, false);
                output.write(o + 5u, velocity.x * inverse_dt, false);
                output.write(o + 6u, velocity.y * inverse_dt, false);
                output.write(o + 7u, velocity.z * inverse_dt, false);
                output.write(o + 8u, vf, false);
                for (std::uint32_t i = 9; i < record_size; ++i) output.write(o + i, 0.0f, false);
            }
        });
    }
};

struct GroundKernel {
    MechanicsKernel<Floats, Floats, Floats,
                    UInts, UInts, UInts,
                    std::uint32_t, std::uint32_t,
                    float, float, float, float> pipeline;

    GroundKernel() {
        pipeline.compile("mechanics-ground", [](
            BufferVar<float> world, BufferVar<float> bounds, BufferVar<float> output,
            BufferVar<std::uint32_t> indices, BufferVar<std::uint32_t> nodes, BufferVar<std::uint32_t> leaves,
            Uint node_count, Uint walker_count,
            Float px, Float py, Float pz, Float drop) {
            // Walkers take disjoint strides through each leaf, so even a large
            // unsplittable leaf is processed in parallel without a candidate
            // cap. All lanes take the same bounds-dependent DFS branches.
            Uint lane;
            lane = dispatch_id();
            $if (lane < walker_count) {
                Float y, nx, ny, nz;
                y = -huge;
                nx = 0.0f;
                ny = 1.0f;
                nz = 0.0f;
                Uint node, best_tri, visited, tested;
                node = 0u;
                best_tri = std::numeric_limits<std::uint32_t>::max();
                visited = 0u;
                tested = 0u;
                $while (node < node_count) {
                    visited = visited + 1u;
                    Bool overlap;
                    overlap = true;
                    // Prune only the vertical probe column in X/Z. The old
                    // float plane-height expression can exceed a vertex's Y
                    // bound through cancellation at large world offsets; its
                    // height/drop predicate remains authoritative below.
                    for (std::uint32_t axis = 0; axis < 3; axis += 2) {
                        Float lo, hi, margin, qlo, qhi;
                        lo = bounds.read(node * bounds_size + axis, false);
                        hi = bounds.read(node * bounds_size + axis + 3u, false);
                        // All three barycentric weights may be as low as
                        // -1e-4. Their accepted projection can therefore extend
                        // up to 2e-4 of a triangle's axis extent beyond its AABB.
                        // Node extent bounds every contained triangle's extent;
                        // add a coordinate-scaled float roundoff allowance too.
                        margin = 2e-4f * (hi - lo) + 1e-5f +
                                 2e-6f * max(abs(lo), abs(hi));
                        if (axis == 0) { qlo = px; qhi = px; }
                        else { qlo = pz; qhi = pz; }
                        $if ((lo - margin > qhi) || (qlo > hi + margin)) { overlap = false; }
                    }
                    $if (bounds.read(node * bounds_size + 6u, false) > 0.0f) { overlap = true; }
                    Uint meta;
                    meta = node * node_size;
                    $if (overlap) {
                        $if (nodes.read(meta + 4u, false) == 1u) {
                            Uint k, end;
                            k = nodes.read(meta, false) + lane;
                            end = nodes.read(meta, false) + nodes.read(meta + 1u, false);
                            $while (k < end) {
                                Uint tri;
                                tri = leaves.read(k, false);
                                tested = tested + 1u;
                                std::array<M::Vec3, 3> v;
                                for (std::uint32_t c = 0; c < 3; ++c) v[c] = load3(world, indices.read(tri * 3u + c, false) * 3u);
                                auto e1 = M::sub(v[1], v[0]);
                                auto e2 = M::sub(v[2], v[0]);
                                auto n = M::cross(e1, e2);
                                Float len;
                                len = sqrt(M::dot(n, n));
                                $if ((len >= 1e-8f) && (n.y >= 0.1f * len)) {
                                    Float h;
                                    h = (M::dot(n, v[0]) - n.x * px - n.z * pz) / n.y;
                                    $if ((h <= py + 0.05f) && (h >= py - drop)) {
                                        Float x, z, d00, d01, d02, d11, d12, den;
                                        x = px - v[0].x;
                                        z = pz - v[0].z;
                                        d00 = e2.x * e2.x + e2.z * e2.z;
                                        d01 = e2.x * e1.x + e2.z * e1.z;
                                        d02 = e2.x * x + e2.z * z;
                                        d11 = e1.x * e1.x + e1.z * e1.z;
                                        d12 = e1.x * x + e1.z * z;
                                        den = d00 * d11 - d01 * d01;
                                        $if (abs(den) >= 1e-10f) {
                                            Float u, t;
                                            u = (d11 * d02 - d01 * d12) / den;
                                            t = (d00 * d12 - d01 * d02) / den;
                                            $if ((u >= -1e-4f) && (t >= -1e-4f) && (u + t <= 1.0001f) &&
                                                ((h > y) || ((h == y) && (tri < best_tri)))) {
                                                y = h;
                                                nx = n.x / len;
                                                ny = n.y / len;
                                                nz = n.z / len;
                                                best_tri = tri;
                                            }
                                        }
                                    }
                                }
                                k = k + walker_count;
                            }
                            node = nodes.read(meta + 2u, false);
                        }
                        $else { node = nodes.read(meta + 3u, false); }
                    }
                    $else { node = nodes.read(meta + 2u, false); }
                }
                Uint o;
                o = lane * record_size;
                output.write(o, y, false);
                output.write(o + 1u, nx, false);
                output.write(o + 2u, ny, false);
                output.write(o + 3u, nz, false);
                Float vf, tf, best;
                vf = 0.0f;
                $if (lane == 0u) { vf = ocarina::cast<float>(visited); }
                tf = ocarina::cast<float>(tested);
                best = ocarina::cast<float>(best_tri);
                output.write(o + 4u, vf, false);
                output.write(o + 5u, tf, false);
                output.write(o + 6u, best, false);
                for (std::uint32_t i = 7; i < record_size; ++i) output.write(o + i, 0.0f, false);
            }
        });
    }
};

#include "gpu_mesh_motion.h"

enum class Reduction { Sweep, Contact, Vertex, Ground };
struct ReduceKernel {
    MechanicsKernel<Floats, Floats,
                    std::uint32_t> pipeline;

    explicit ReduceKernel(Reduction kind) {
        constexpr const char* names[]{"mechanics-reduce-sweep", "mechanics-reduce-contact",
                                      "mechanics-reduce-vertex", "mechanics-reduce-ground"};
        pipeline.compile(names[static_cast<unsigned>(kind)], [kind](
            BufferVar<float> input, BufferVar<float> output,
            Uint count) {
            Uint lane, first;
            lane = dispatch_id();
            first = lane * fan;
            $if (first < count) {
                std::array<Float, record_size> r;
                for (std::uint32_t i = 0; i < record_size; ++i) r[i] = input.read(first * record_size + i, false);
                for (std::uint32_t child = 1; child < fan; ++child) {
                    $if (first + child < count) {
                        std::array<Float, record_size> s;
                        for (std::uint32_t i = 0; i < record_size; ++i) s[i] = input.read((first + child) * record_size + i, false);
                        if (kind == Reduction::Sweep) {
                            $if (s[0] < r[0]) {
                                for (int i=0;i<record_size;++i) r[i]=s[i];
                            }
                        } else if (kind == Reduction::Contact) {
                            merge_contact_record(r, s);
                        } else if (kind == Reduction::Vertex) {
                            $if ((s[0] < r[0]) || ((s[0] == r[0]) && (s[3] < r[3]))) {
                                for (int i = 0; i < 4; ++i) r[i] = s[i];
                            }
                            $if ((s[4] < r[4]) || ((s[4] == r[4]) && (s[8] < r[8]))) {
                                for (int i = 4; i < 9; ++i) r[i] = s[i];
                            }
                        } else {
                            $if ((s[0] > r[0]) || ((s[0] == r[0]) && (s[6] < r[6]))) {
                                for (int i = 0; i < 4; ++i) r[i] = s[i];
                                r[6] = s[6];
                            }
                            r[4] = r[4] + s[4];
                            r[5] = r[5] + s[5];
                        }
                    }
                }
                for (std::uint32_t i = 0; i < record_size; ++i) output.write(lane * record_size + i, r[i], false);
            }
        });
    }
};

struct MeshLayout {
    std::uint32_t vertices{}, triangles{}, node_count{};
    std::uint32_t ground_walkers{1};
    HardwareBuffer indices, nodes, leaves, order;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> levels;
    bool closed{};
    float winding{1.0f};
};
using Uploads = std::vector<std::pair<HardwareBuffer, HardwareBuffer>>;
struct ModelBinding : MeshLayout {
    HardwareBuffer bind_positions;
    Uploads uploads;
};
struct Mesh : MeshLayout {
    explicit Mesh(const MeshLayout& layout) : MeshLayout(layout) {}
    std::shared_ptr<ModelBinding> binding;
    std::uint64_t revision{};
    std::uint64_t shape_version{};
    std::uint64_t snapshot_shape_version{};
    HardwareBuffer local, previous, world, bounds;
    HardwareBuffer ground_snapshot, ground_world, ground_bounds;
    Uploads uploads;
    std::vector<GpuCollisionPipeline::VertexSource> completed_sources;
    GpuCollisionPipeline::Matrix prepared_matrix{}, ground_prepared_matrix{};
    bool world_valid{}, tree_valid{}, pose_initialized{};
    bool snapshot_valid{}, ground_world_valid{}, ground_tree_valid{};
    float pose_dt{};
};
struct Scratch {
    HardwareBuffer data[2], readback;
    std::uint32_t capacity{};
    void ensure(std::uint32_t count) {
        if (count > capacity) {
            data[0] = buffer(std::size_t(count) * record_size);
            data[1] = buffer(std::size_t((count + fan - 1u) / fan) * record_size);
            capacity = count;
        }
        if (!readback) readback = buffer(record_size, /*host_visible=*/true);
    }
};
void validate_instance(const GpuCollisionPipeline::Instance& instance) {
    for (float x : instance.transform)
        if (!std::isfinite(x)) throw std::invalid_argument("Nonfinite GPU collision transform");
}
void validate_point(const GpuCollisionPipeline::Point& point) {
    for (float x : point)
        if (!std::isfinite(x)) throw std::invalid_argument("Nonfinite GPU collision query point");
}
}  // namespace

struct GpuCollisionPipeline::Impl {
    Gpu::Queue executor;
    TransformKernel transform;
    SkinSegmentKernel skin_segments;
    RefitKernel refit;
    ContactKernel contact;
    SurfaceContactKernel surface_contact;
    VertexKernel vertex;
    GroundKernel ground_query;
    std::unique_ptr<MeshSweepKernel> mesh_sweep;
    std::unique_ptr<MeshSweepKernel> mesh_turn;
    std::unique_ptr<MeshSlideKernel> mesh_slide;
    std::unique_ptr<ReduceKernel> reduce_sweep;
    HardwareBuffer motion_state, motion_contact, motion_callback;
    ReduceKernel reduce_contact{Reduction::Contact}, reduce_vertex{Reduction::Vertex}, reduce_ground{Reduction::Ground};
    std::unordered_map<std::uint64_t, std::unique_ptr<Mesh>> meshes;
    std::unordered_map<std::uint64_t, std::weak_ptr<ModelBinding>> models;
    struct CachedContact {
        Pair pair;
        std::uint64_t shape_a{}, shape_b{};
        Contact contact;
    };
    // Only the immediately preceding query batch is retained, bounding memory
    // by active pairs rather than every pair ever seen in a moving scene.
    std::map<std::pair<std::uint64_t,std::uint64_t>, CachedContact> contact_cache;
    std::uint64_t next_shape_version{};
    std::vector<std::unique_ptr<Scratch>> scratch;
    Scratch working, ground_working, contact_pages;
    bool poisoned{};
    std::uint64_t submissions{};
    Gpu::Submission last_receipt;

    // Recording mutates host cache state. If recording/commit fails, prohibit
    // reuse rather than publishing cache flags for commands that never ran.
    struct Recording {
        Impl& owner;
        int exceptions{std::uncaught_exceptions()};
        ~Recording() {
            if (std::uncaught_exceptions() > exceptions) owner.poisoned = true;
        }
    };

    ~Impl() {
        if (last_receipt.data) {
            try {
                executor.wait_completed(last_receipt);
            } catch (...) {
            }
        }
    }
    void usable() const {
        if (poisoned) throw std::runtime_error("GPU collision submission is unconfirmed");
    }
    Mesh& mesh(std::uint64_t key) {
        usable();
        auto it = meshes.find(key);
        if (it == meshes.end()) throw std::invalid_argument("GPU collision mesh is not resident");
        return *it->second;
    }
    // Queries execute sequentially in a batch. Share the large reduction
    // buffers; only each query's 48-byte readback must remain independent.
    void reserve_outputs(std::size_t slots, std::uint32_t count, bool for_ground = false) {
        if (!count) return;
        // Ground uses at most 64 records and must not shrink the large contact
        // workspace between physics steps, which would force reallocation.
        auto& workspace = for_ground ? ground_working : working;
        if (workspace.capacity > std::max<std::uint64_t>(4096u, std::uint64_t(count) * 4u)) workspace = {};
        workspace.ensure(count);
        while (scratch.size() < slots) scratch.push_back(std::make_unique<Scratch>());
        if (scratch.size() > slots) scratch.resize(slots);
        for (auto& s : scratch)
            if (!s->readback) s->readback = buffer(record_size, /*host_visible=*/true);
    }
    Scratch& output(std::size_t slot, std::uint32_t count, bool for_ground = false) {
        const auto& workspace = for_ground ? ground_working : working;
        if (count > workspace.capacity || slot >= scratch.size()) throw std::logic_error("GPU collision scratch was not reserved");
        auto& s = *scratch[slot];
        s.data[0] = workspace.data[0];
        s.data[1] = workspace.data[1];
        return s;
    }
    void clear_scratch() {
        for (auto& s : scratch) {
            s->data[0] = {};
            s->data[1] = {};
        }
    }
    void finish(HardwareExecutor& stream) {
        poisoned = true;
        last_receipt.wait_on(stream);
        {
            GpuPerformance::OperationScope timing{GpuPerformance::Operation::Commit};
            stream.commit();
        }
        ++submissions;
        {
            GpuPerformance::OperationScope timing{GpuPerformance::Operation::Wait};
            stream.wait();
        }
        last_receipt = {};
        poisoned = false;
        clear_scratch();
    }
    void finish(Gpu::Stream& stream, bool wait_for_completion) {
        poisoned = true;
        // Chain device work, including disjoint meshes, without a CPU fence
        // between pose capture and its consumer. Queue submissions retain the
        // recorded buffers until completion; staging is never rewritten.
        if (last_receipt.data) executor.wait(last_receipt);
        {
            GpuPerformance::OperationScope timing{GpuPerformance::Operation::Commit};
            last_receipt = stream << Gpu::commit();
        }
        ++submissions;
        if (wait_for_completion) {
            GpuPerformance::OperationScope timing{GpuPerformance::Operation::Wait};
            executor.wait_completed(last_receipt);
            last_receipt = {};
        }
        poisoned = false;
        clear_scratch();
    }
    void record_uploads(auto& stream, Uploads& uploads) {
        for (const auto& [src, dst] : uploads) {
            const auto bytes = dst.getElementCount() * dst.getElementSize();
            GpuPerformance::record_upload(bytes);
            stream << src.copyTo(dst, 0, 0, bytes);
            in_flight_uploads.push_back(src);
        }
        uploads.clear();
    }
    // Full, ordered poses can reuse the history allocation as the new
    // destination. Partial or overlapping updates must keep the untouched
    // vertices and retain their ordered write semantics.
    void capture_poses(auto& stream, std::span<const VertexUpdate* const> changed) {
        using Segment = std::tuple<std::uint32_t, std::uint32_t, Matrix>;
        std::map<Segment, ocarina::BindlessArray> runs;
        auto record = [&](const Segment& segment, const ocarina::BindlessArray& rows) {
            const auto& [width, base, matrix] = segment;
            const auto count = width * (rows.buffer_num() / 2u);
            skin_segments.pipeline.record(stream, count, rows, width, base, column(matrix, 0),
                                          column(matrix, 4), column(matrix, 8), column(matrix, 12));
        };
        for (auto* entry : changed) {
            auto& m = mesh(entry->key);
            m.pose_dt = entry->pose_dt;
            m.shape_version = ++next_shape_version;
            std::uint32_t end = 0;
            bool ordered = true;
            for (const auto& s : entry->sources) {
                if (s.vertex_base != end || !s.vertex_count) {
                    ordered = false;
                    break;
                }
                end += s.vertex_count;
            }
            const bool complete = ordered && end == m.vertices;
            record_uploads(stream, m.binding->uploads);
            if (complete) {
                m.uploads.clear();
                if (m.pose_initialized) std::swap(m.local, m.previous);
            } else {
                record_uploads(stream, m.uploads);
                if (m.pose_initialized) {
                    const auto bytes = std::size_t(m.vertices) * 3u * sizeof(float);
                    GpuPerformance::record_device_copy(bytes);
                    stream << m.local.copyTo(m.previous, 0, 0, bytes);
                }
            }
            for (const auto& s : entry->sources) {
                if (!complete || changed.size() < 2) {
                    transform.record(stream, s.vertex_count, s.buffer, m.local, s.vertex_base, 8u, s.transform);
                    continue;
                }
                auto it = runs.try_emplace(Segment{s.vertex_count, s.vertex_base, s.transform}).first;
                auto& rows = it->second;
                rows.emplace(s.buffer);
                rows.emplace(m.local);
                if (rows.buffer_num() / 2u >= std::min(128u, UINT32_MAX / s.vertex_count)) {
                    record(it->first, rows);
                    runs.erase(it);
                }
            }
            m.world_valid = m.tree_valid = false;
        }
        for (const auto& [segment, rows] : runs) record(segment, rows);
        for (auto* entry : changed) {
            auto& m = mesh(entry->key);
            if (m.pose_initialized) continue;
            const auto bytes = std::size_t(m.vertices) * 3u * sizeof(float);
            GpuPerformance::record_device_copy(bytes);
            stream << m.local.copyTo(m.previous, 0, 0, bytes);
            m.pose_initialized = true;
        }
    }
    void prepare(auto& stream, const Instance& instance, bool tree, bool world = true) {
        auto& m = mesh(instance.key);
        // The first consumer submits the shared topology, even if the
        // original instance was removed before doing any work.
        record_uploads(stream, m.binding->uploads);
        record_uploads(stream, m.uploads);

        if (!world) return;
        if (!m.world_valid || m.prepared_matrix != instance.transform) {
            transform.record(stream, m.vertices, m.local, m.world, 0u, 3u, instance.transform);
            m.prepared_matrix = instance.transform;
            m.world_valid = true;
            m.tree_valid = false;
        }
        if (tree && !m.tree_valid) {
            refit_tree(stream, m, m.world, m.bounds);
            m.tree_valid = true;
        }
    }
    void refit_tree(auto& stream, const Mesh& m, const HardwareBuffer& vertices, const HardwareBuffer& bounds) {
        for (const auto& [offset, count] : m.levels) {
            refit.pipeline.record(stream, count, vertices, bounds, m.indices, m.nodes, m.leaves, m.order, offset, count);
        }
    }
    void prepare_ground_snapshot(auto& stream, const Instance& instance) {
        auto& m = mesh(instance.key);
        // snapshot_ground already consumed bind uploads and captured the local
        // pose. Preparing a snapshot must not transform or refit the live pose.
        if (!m.ground_world_valid || m.ground_prepared_matrix != instance.transform) {
            transform.record(stream, m.vertices, m.ground_snapshot, m.ground_world, 0u, 3u, instance.transform);
            m.ground_prepared_matrix = instance.transform;
            m.ground_world_valid = true;
            m.ground_tree_valid = false;
        }
        if (!m.ground_tree_valid) {
            refit_tree(stream, m, m.ground_world, m.ground_bounds);
            m.ground_tree_valid = true;
        }
    }
    std::vector<HardwareBuffer> in_flight_uploads;
    void reduce(auto& stream, Scratch& s, std::uint32_t count, ReduceKernel& kernel,
                const HardwareBuffer* destination = nullptr, std::uint32_t destination_record = 0) {
        unsigned source = 0;
        while (count > 1u) {
            const auto output_count = (count + fan - 1u) / fan;
            kernel.pipeline.record(stream, output_count, s.data[source], s.data[1u - source], count);
            count = output_count;
            source = 1u - source;
        }
        if (destination) {
            GpuPerformance::record_device_copy(record_size * sizeof(float));
            stream << s.data[source].copyTo(*destination, 0,
                std::size_t(destination_record) * record_size * sizeof(float), record_size * sizeof(float));
        } else {
            GpuPerformance::record_readback(record_size * sizeof(float));
            stream << s.data[source].copyTo(s.readback, 0, 0, record_size * sizeof(float));
        }
    }
    std::array<float, record_size> read(std::size_t slot) {
        std::array<float, record_size> r{};
        if (!scratch[slot]->readback.copyToData(std::span(r))) throw std::runtime_error("GPU collision result readback failed");
        return r;
    }
};

GpuCollisionPipeline::GpuCollisionPipeline() : impl_(std::make_unique<Impl>()) {}
GpuCollisionPipeline::~GpuCollisionPipeline() = default;

static std::shared_ptr<ModelBinding> build_binding(const MechanicsInternal::CollisionMesh& input,
                                                   const MechanicsInternal::TriangleOctree& tree) {
    if (input.vertices.empty() || input.vertices.size() > max_items || input.triangles.size() > max_items || tree.nodes.size() > max_items)
        throw std::invalid_argument("GPU collision mesh exceeds supported dispatch size or has no vertices");
    auto m = std::make_shared<ModelBinding>();
    m->vertices = static_cast<std::uint32_t>(input.vertices.size());
    m->triangles = static_cast<std::uint32_t>(input.triangles.size());
    m->node_count = static_cast<std::uint32_t>(tree.nodes.size());
    if (m->triangles && !m->node_count) throw std::invalid_argument("GPU collision triangle mesh has no octree");
    std::vector<float> positions(std::size_t(m->vertices) * 3u);
    for (std::size_t i = 0; i < input.vertices.size(); ++i) {
        validate_point({input.vertices[i].x, input.vertices[i].y, input.vertices[i].z});
        positions[i * 3] = input.vertices[i].x;
        positions[i * 3 + 1] = input.vertices[i].y;
        positions[i * 3 + 2] = input.vertices[i].z;
    }
    std::vector<std::uint32_t> indices(std::size_t(m->triangles) * 3u);
    if (!std::is_sorted(input.submeshes.begin(), input.submeshes.end(),
        [](const auto& a, const auto& b) { return a.triangle_base < b.triangle_base; }))
        throw std::invalid_argument("Collision segments are not in triangle order");
    std::size_t segment = 0;
    // Resolve every uint16 corner through its segment without the legacy
    // uint16(vertex_count) assertion (65536 is a valid segment size).
    for (std::uint32_t t = 0; t < m->triangles; ++t) {
        while (segment < input.submeshes.size() &&
               t >= std::uint64_t(input.submeshes[segment].triangle_base) + input.submeshes[segment].triangle_count)
            ++segment;
        for (int c = 0; c < 3; ++c) {
            std::uint32_t v = input.triangles[t][c];
            bool found = input.submeshes.empty();
            if (segment < input.submeshes.size()) {
                const auto& s = input.submeshes[segment];
                if (t >= s.triangle_base && t - s.triangle_base < s.triangle_count) {
                    if (v >= s.vertex_count) throw std::invalid_argument("GPU collision segment index out of range");
                    v += s.vertex_base;
                    found = true;
                }
            }
            if (!found || v >= m->vertices) throw std::invalid_argument("GPU collision vertex index out of range");
            indices[t * 3u + c] = v;
        }
    }
    // Import seams duplicate vertices. Weld positions only for the topology
    // check; rendering/skinning indices and deformation buffers stay intact.
    std::map<std::array<float, 3>, std::uint32_t> welded;
    std::vector<std::uint32_t> vertex_ids(m->vertices);
    for (std::uint32_t v = 0; v < m->vertices; ++v) {
        const auto& p = input.vertices[v];
        vertex_ids[v] = welded.try_emplace({p.x, p.y, p.z}, static_cast<std::uint32_t>(welded.size())).first->second;
    }
    struct EdgeUse { unsigned count{}; int orientation{}; };
    std::map<std::pair<std::uint32_t, std::uint32_t>, EdgeUse> edges;
    double volume = 0;
    const auto origin = input.vertices.front();
    for (std::uint32_t t = 0; t < m->triangles; ++t) {
        for (std::uint32_t c = 0; c < 3; ++c) {
            const auto a = vertex_ids[indices[t * 3 + c]], b = vertex_ids[indices[t * 3 + (c + 1) % 3]];
            auto& use = edges[{std::min(a, b), std::max(a, b)}];
            ++use.count; use.orientation += a < b ? 1 : -1;
        }
        const auto a = input.vertices[indices[t * 3]] - origin;
        const auto b = input.vertices[indices[t * 3 + 1]] - origin;
        const auto c = input.vertices[indices[t * 3 + 2]] - origin;
        volume += double(a.x) * (double(b.y) * c.z - double(b.z) * c.y) +
                  double(a.y) * (double(b.z) * c.x - double(b.x) * c.z) +
                  double(a.z) * (double(b.x) * c.y - double(b.y) * c.x);
    }
    m->closed = !edges.empty() && volume != 0 && std::all_of(edges.begin(), edges.end(), [](const auto& edge) {
        return edge.first.first != edge.first.second && edge.second.count == 2 && edge.second.orientation == 0;
    });
    m->winding = volume < 0 ? -1.0f : 1.0f;
    std::vector<std::uint32_t> nodes(std::size_t(m->node_count) * node_size), order;
    std::vector<std::vector<std::uint32_t>> levels;
    std::vector<bool> seen(m->node_count), seen_tris(m->triangles);
    auto visit = [&](auto&& self, std::uint32_t n, std::size_t depth) -> std::uint32_t {
        if (n >= m->node_count || seen[n] || depth > 21) throw std::invalid_argument("Invalid GPU collision octree");
        seen[n] = true;
        if (levels.size() <= depth) levels.resize(depth + 1);
        levels[depth].push_back(n);
        const auto& src = tree.nodes[n];
        auto* dst = nodes.data() + std::size_t(n) * node_size;
        dst[0] = src.tri_begin;
        dst[1] = src.tri_count;
        dst[3] = src.child_begin;
        dst[4] = src.child_count == 0;
        dst[5] = src.child_count;
        std::uint32_t end = n + 1;
        if (src.child_count) {
            if (src.child_count > 8 || src.child_begin != n + 1) throw std::invalid_argument("Invalid GPU octree children");
            end = src.child_begin;
            for (std::uint32_t c = 0; c < src.child_count; ++c) {
                dst[6 + c] = end;
                end = self(self, end, depth + 1);
            }
        } else {
            if (std::uint64_t(src.tri_begin) + src.tri_count > tree.leaf_tris.size()) throw std::invalid_argument("Invalid GPU octree leaf range");
            m->ground_walkers = std::max(m->ground_walkers, std::min(src.tri_count, threads));
            for (std::uint32_t k = 0; k < src.tri_count; ++k) {
                const auto t = tree.leaf_tris[src.tri_begin + k];
                if (t >= m->triangles || seen_tris[t]) throw std::invalid_argument("Invalid GPU octree leaf triangle");
                seen_tris[t] = true;
            }
        }
        dst[2] = end;
        return end;
    };
    if (m->node_count && (visit(visit, 0, 0) != m->node_count || std::find(seen_tris.begin(), seen_tris.end(), false) != seen_tris.end()))
        throw std::invalid_argument("Incomplete GPU collision octree");
    for (auto it = levels.rbegin(); it != levels.rend(); ++it) {
        m->levels.emplace_back(static_cast<std::uint32_t>(order.size()), static_cast<std::uint32_t>(it->size()));
        order.insert(order.end(), it->begin(), it->end());
    }
    auto init = [&](auto& target, const auto& data) {
        target = buffer(data.size());
        if (!data.empty()) m->uploads.emplace_back(upload(data), target);
    };
    m->bind_positions = upload(positions);
    init(m->indices, indices);
    init(m->nodes, nodes);
    init(m->leaves, tree.leaf_tris);
    init(m->order, order);
    return m;
}
void GpuCollisionPipeline::set_mesh(std::uint64_t key, std::uint64_t revision,
                                    const MechanicsInternal::CollisionMesh& input, const MechanicsInternal::TriangleOctree& tree) {
    set_mesh_impl(key, revision, input, tree, false);
}
void GpuCollisionPipeline::set_mesh_impl(std::uint64_t key, std::uint64_t revision,
                                         const MechanicsInternal::CollisionMesh& input,
                                         const MechanicsInternal::TriangleOctree& tree, bool share_model) {
    GpuPerformance::Scope performance{"collision.set_mesh"};
    impl_->usable();
    if (contains(key, revision)) return;
    std::shared_ptr<ModelBinding> binding;
    if (share_model) binding = impl_->models[revision].lock();
    if (!binding) {
        binding = build_binding(input, tree);
        if (share_model) impl_->models[revision] = binding;
    }
    auto m = std::make_unique<Mesh>(*binding);
    m->binding = binding;
    m->revision = revision;
    m->shape_version = ++impl_->next_shape_version;
    // Position history, deformed bounds and contact state belong to the
    // actor. Only initialization reads the immutable bind-pose staging.
    m->local = buffer(std::size_t(m->vertices) * 3u);
    m->previous = buffer(std::size_t(m->vertices) * 3u);
    m->uploads.emplace_back(binding->bind_positions, m->local);
    m->uploads.emplace_back(binding->bind_positions, m->previous);
    if (!share_model) binding->bind_positions = {};
    m->world = buffer(std::size_t(m->vertices) * 3u);
    m->bounds = buffer(std::size_t(m->node_count) * bounds_size);
    impl_->meshes[key] = std::move(m);
}
bool GpuCollisionPipeline::contains(std::uint64_t key) const { return impl_->meshes.contains(key); }
bool GpuCollisionPipeline::contains(std::uint64_t key, std::uint64_t revision) const {
    const auto it = impl_->meshes.find(key);
    return it != impl_->meshes.end() && it->second->revision == revision;
}
void GpuCollisionPipeline::prepare_instances(std::span<const Instance> instances) {
    GpuPerformance::Scope performance{"collision.prepare"};
    GpuPerformance::record_work_items(instances.size());
    impl_->usable();
    if (instances.empty()) return;
    bool needs_prepare = false;
    for (const auto& instance : instances) {
        const auto& m = impl_->mesh(instance.key);
        for (float value : instance.transform)
            if (!std::isfinite(value)) throw std::invalid_argument("Invalid GPU collision transform");
        needs_prepare |= !m.uploads.empty() || !m.world_valid ||
            !m.tree_valid || m.prepared_matrix != instance.transform;
    }
    if (!needs_prepare) return;
    Impl::Recording recording{*impl_};
    HardwareExecutor stream;
    for (const auto& instance : instances) impl_->prepare(stream, instance, true);
    impl_->finish(stream);
    impl_->in_flight_uploads.clear();
}
void GpuCollisionPipeline::update_vertices(std::uint64_t key, std::span<const VertexSource> sources, float pose_dt) {
    const VertexUpdate update{key, sources, pose_dt};
    update_vertices(std::span(&update, 1));
}
void GpuCollisionPipeline::update_vertices(std::span<const VertexUpdate> updates, bool wait_for_completion) {
    GpuPerformance::Scope performance{"collision.update"};
    GpuPerformance::record_work_items(updates.size());
    impl_->usable();
    if (updates.empty()) return;
    std::unordered_set<std::uint64_t> keys;
    keys.reserve(updates.size());
    std::vector<const VertexUpdate*> changed;
    // Reject the entire batch before changing source lists, pose history, or
    // cache flags. In particular, an invalid later entry must not advance an
    // earlier mesh's history or consume its pending bind uploads.
    for (const auto& update : updates) {
        auto& m = impl_->mesh(update.key);
        if (!keys.insert(update.key).second) throw std::invalid_argument("Duplicate GPU collision vertex update");
        if (!std::isfinite(update.pose_dt) || update.pose_dt < 0.0f) throw std::invalid_argument("Invalid GPU collision pose time");
        for (const auto& s : update.sources) {
            if (!s.buffer || std::uint64_t(s.vertex_base) + s.vertex_count > m.vertices || s.buffer.getElementCount() * s.buffer.getElementSize() < std::uint64_t(s.vertex_count) * 32u)
                throw std::invalid_argument("Invalid GPU collision skin source");
            for (float v : s.transform)
                if (!std::isfinite(v)) throw std::invalid_argument("Invalid GPU collision source transform");
        }
        const bool reuse = m.pose_initialized && std::equal(update.sources.begin(), update.sources.end(),
            m.completed_sources.begin(), m.completed_sources.end(), [](const auto& a, const auto& b) {
                return a.revision != 0 && a.revision == b.revision && a.buffer == b.buffer &&
                    a.vertex_base == b.vertex_base && a.vertex_count == b.vertex_count && a.transform == b.transform;
            });
        if (!reuse) changed.push_back(&update);
    }
    // A stationary pose has zero surface velocity even if its previous pose
    // differs. No history copy, world transform, or refit is needed to express it.
    for (const auto& update : updates) impl_->mesh(update.key).pose_dt = 0.0f;
    if (changed.empty()) {
        if (wait_for_completion && impl_->last_receipt.data) {
            impl_->poisoned = true;
            GpuPerformance::OperationScope timing{GpuPerformance::Operation::Wait};
            impl_->executor.wait_completed(impl_->last_receipt);
            impl_->last_receipt = {};
            impl_->poisoned = false;
        }
        return;
    }
    // Capture source contents now: skin outputs are reused on the next animation
    // tick, including when physics is paused. This is a device-only transfer.
    Impl::Recording recording{*impl_};
    auto stream = impl_->executor.stream();
    impl_->capture_poses(stream, changed);
    impl_->finish(stream, wait_for_completion);
    impl_->in_flight_uploads.clear();
    for (const auto* update : changed)
        impl_->mesh(update->key).completed_sources.assign(update->sources.begin(), update->sources.end());
}
std::uint64_t GpuCollisionPipeline::submission_count() const noexcept { return impl_->submissions; }

void GpuCollisionPipeline::snapshot_ground(std::span<const std::uint64_t> keys) {
    GpuPerformance::Scope performance{"collision.snapshot"};
    GpuPerformance::record_work_items(keys.size());
    impl_->usable();
    if (keys.empty()) return;
    std::vector<std::uint64_t> changed;
    std::unordered_set<std::uint64_t> seen;
    for (auto key : keys) {
        const auto& m = impl_->mesh(key);
        if (seen.insert(key).second &&
            (!m.snapshot_valid || m.snapshot_shape_version != m.shape_version))
            changed.push_back(key);
    }
    if (changed.empty()) return;
    Impl::Recording recording{*impl_};
    HardwareExecutor stream;
    Matrix identity{};
    identity[0] = identity[5] = identity[10] = identity[15] = 1;
    for (auto key : changed) {
        auto& m = impl_->mesh(key);
        // A local snapshot must not overwrite the live world transform cache.
        impl_->prepare(stream, {key, identity}, false, false);
        if (!m.ground_snapshot) {
            m.ground_snapshot = buffer(std::size_t(m.vertices) * 3u);
            m.ground_world = buffer(std::size_t(m.vertices) * 3u);
            m.ground_bounds = buffer(std::size_t(m.node_count) * bounds_size);
        }
        const auto bytes = m.local.getElementCount() * m.local.getElementSize();
        GpuPerformance::record_device_copy(bytes);
        stream << m.local.copyTo(m.ground_snapshot, 0, 0, bytes);
        m.snapshot_valid = true;
        m.snapshot_shape_version = m.shape_version;
        m.ground_world_valid = false;
        m.ground_tree_valid = false;
    }
    impl_->finish(stream);
    impl_->in_flight_uploads.clear();
}

std::vector<GpuCollisionPipeline::Contact> GpuCollisionPipeline::contacts(std::span<const Pair> pairs) {
    GpuPerformance::Scope performance{"collision.contacts"};
    GpuPerformance::record_work_items(pairs.size());
    impl_->usable();
    std::vector<Contact> result(pairs.size());
    if (pairs.empty()) { impl_->contact_cache.clear(); return result; }
    std::vector<bool> cached(pairs.size(), false);
    std::uint32_t max_count = 0, max_pages = 0;
    const auto pages = [](std::uint32_t n) { return (n + contact_page_size - 1u) / contact_page_size; };
    for (const auto& p : pairs) {
        impl_->mesh(p.a.key);
        impl_->mesh(p.b.key);
        validate_instance(p.a);
        validate_instance(p.b);
        if (p.a.key == p.b.key) throw std::invalid_argument("GPU collision self pair");
        if (!std::isfinite(p.threshold) || p.threshold < 0.0f) throw std::invalid_argument("Invalid GPU collision contact threshold");
        const auto a = impl_->mesh(p.a.key).triangles, b = impl_->mesh(p.b.key).triangles;
        max_pages = std::max(max_pages, pages(std::min(a,b)) + 2u);
        max_count = std::max(max_count, std::max(surface_walkers, std::min(contact_page_size, std::min(a,b))));
    }
    for (std::size_t i=0;i<pairs.size();++i) {
        const auto& p = pairs[i];
        const auto entry = impl_->contact_cache.find({p.a.key,p.b.key});
        if (entry == impl_->contact_cache.end()) continue;
        const auto& old = entry->second;
        if (old.shape_a == impl_->mesh(p.a.key).shape_version && old.shape_b == impl_->mesh(p.b.key).shape_version &&
            old.pair.a.transform == p.a.transform && old.pair.b.transform == p.b.transform && old.pair.threshold == p.threshold) {
            result[i] = old.contact;
            cached[i] = true;
        }
    }
    const auto remember_results = [&] {
        decltype(impl_->contact_cache) next_cache;
        for (std::size_t i=0;i<pairs.size();++i) {
            const auto& p = pairs[i];
            next_cache.insert_or_assign({p.a.key,p.b.key}, Impl::CachedContact{
                p, impl_->mesh(p.a.key).shape_version, impl_->mesh(p.b.key).shape_version, result[i]});
        }
        impl_->contact_cache = std::move(next_cache);
    };
    if (std::all_of(cached.begin(),cached.end(),[](bool value){return value;})) {
        remember_results();
        return result;
    }
    impl_->reserve_outputs(pairs.size(), max_count);
    impl_->contact_pages.ensure(max_pages);
    Impl::Recording recording{*impl_};
    HardwareExecutor stream;
    bool work = false;
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        if (cached[i]) continue;
        const auto& p = pairs[i];
        auto& a = impl_->mesh(p.a.key);
        auto& b = impl_->mesh(p.b.key);
        if (!a.triangles || !b.triangles) continue;
        work = true;
        impl_->prepare(stream, p.a, true);
        impl_->prepare(stream, p.b, true);
        auto& s = impl_->output(i, max_count);
        std::uint32_t page_index = 0;
        const bool reverse = a.triangles > b.triangles;
        auto& from = reverse ? b : a;
        auto& to = reverse ? a : b;
        for (std::uint32_t first = 0; first < from.triangles; first += contact_page_size) {
            const auto count = std::min(contact_page_size, from.triangles - first);
            impl_->contact.pipeline.record(stream, count, from.world, to.world, to.bounds, s.data[0],
                                           from.indices, to.indices, to.nodes, to.leaves,
                                           count, first, to.node_count, reverse ? 1u : 0u, p.threshold);
            impl_->reduce(stream, s, count, impl_->reduce_contact, &impl_->contact_pages.data[0], page_index++);
        }
        const auto determinant = [](const Matrix& m) {
            return m[0] * (m[5] * m[10] - m[9] * m[6]) - m[4] * (m[1] * m[10] - m[9] * m[2]) + m[8] * (m[1] * m[6] - m[5] * m[2]);
        };
        const auto surface_pass = [&](Mesh& from, Mesh& to, float from_det, float to_det, bool reverse) {
            const auto count = std::min(surface_walkers, from.triangles * 7u);
            const auto closed = to.closed && std::abs(to_det) > 1e-12f ? 1u : 0u;
            const auto source_closed = from.closed && std::abs(from_det) > 1e-12f ? 1u : 0u;
            impl_->surface_contact.pipeline.record(
                stream, count, from.world, to.world, to.bounds, from.bounds, s.data[0],
                from.indices, to.indices, from.nodes, from.leaves, to.nodes, to.leaves,
                count, to.node_count, from.node_count, closed, source_closed, reverse ? 1u : 0u,
                p.threshold, to_det < 0 ? -to.winding : to.winding, from_det < 0 ? -from.winding : from.winding);
            impl_->reduce(stream, s, count, impl_->reduce_contact, &impl_->contact_pages.data[0], page_index++);
        };
        surface_pass(a, b, determinant(p.a.transform), determinant(p.b.transform), false);
        surface_pass(b, a, determinant(p.b.transform), determinant(p.a.transform), true);
        impl_->contact_pages.readback = s.readback;
        impl_->reduce(stream, impl_->contact_pages, page_index, impl_->reduce_contact);
    }
    if (work) {
        impl_->finish(stream);
        impl_->in_flight_uploads.clear();
    }
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        if (cached[i]) continue;
        if (!impl_->mesh(pairs[i].a.key).triangles || !impl_->mesh(pairs[i].b.key).triangles) continue;
        const auto r = impl_->read(i);
        auto& out = result[i];
        out.has_contact = r[7] > 0;
        out.penetration = out.has_contact ? r[0] : 0.0f;
        out.normal = {r[1], r[2], r[3]};
        if (out.has_contact) {
            out.point = {r[4] / r[7], r[5] / r[7], r[6] / r[7]};
            if (r[9] >= 0) {
                out.triangle_a = static_cast<int>(r[8]);
                out.triangle_b = static_cast<int>(r[9]);
            }
        }
    }
    remember_results();
    return result;
}
std::vector<GpuCollisionPipeline::VertexResult> GpuCollisionPipeline::sample_vertices(std::span<const VertexQuery> queries) {
    GpuPerformance::Scope performance{"collision.vertices"};
    GpuPerformance::record_work_items(queries.size());
    impl_->usable();
    std::vector<VertexResult> result(queries.size());
    if (queries.empty()) return result;
    std::uint32_t max_count = 0;
    for (const auto& q : queries) {
        validate_instance(q.instance);
        validate_point(q.contact_model);
        max_count = std::max(max_count, impl_->mesh(q.instance.key).vertices);
    }
    impl_->reserve_outputs(queries.size(), max_count);
    Impl::Recording recording{*impl_};
    HardwareExecutor stream;
    for (std::size_t i = 0; i < queries.size(); ++i) {
        const auto& q = queries[i];
        auto& m = impl_->mesh(q.instance.key);
        impl_->prepare(stream, q.instance, false);
        auto& s = impl_->output(i, m.vertices);
        const auto& matrix = q.instance.transform;
        const float inverse_dt = m.pose_dt > 1e-10f ? 1.0f / m.pose_dt : 0.0f;
        impl_->vertex.pipeline.record(stream, m.vertices, m.local, m.previous, m.world, s.data[0], m.vertices,
                                      q.contact_model[0], q.contact_model[1], q.contact_model[2], inverse_dt,
                                      column(matrix, 0), column(matrix, 4), column(matrix, 8));
        impl_->reduce(stream, s, m.vertices, impl_->reduce_vertex);
    }
    impl_->finish(stream);
    impl_->in_flight_uploads.clear();
    for (std::size_t i = 0; i < queries.size(); ++i) {
        const auto r = impl_->read(i);
        result[i] = {{r[1], r[0], r[2]}, {r[5], r[6], r[7]}, static_cast<std::uint32_t>(r[3])};
    }
    return result;
}
std::vector<GpuCollisionPipeline::GroundResult> GpuCollisionPipeline::ground(std::span<const GroundQuery> queries) {
    GpuPerformance::Scope performance{"collision.ground"};
    GpuPerformance::record_work_items(queries.size());
    impl_->usable();
    std::vector<GroundResult> result(queries.size());
    if (queries.empty()) return result;
    std::uint32_t max_count = 0;
    for (const auto& q : queries) {
        auto& m = impl_->mesh(q.instance.key);
        validate_instance(q.instance);
        validate_point(q.probe);
        if (!std::isfinite(q.max_drop) || q.max_drop < 0) throw std::invalid_argument("Invalid GPU collision ground drop");
        if (q.use_snapshot && !m.snapshot_valid) throw std::invalid_argument("GPU collision ground snapshot is not available");
        if (m.triangles) max_count = std::max(max_count, m.ground_walkers);
    }
    impl_->reserve_outputs(queries.size(), max_count, true);
    Impl::Recording recording{*impl_};
    HardwareExecutor stream;
    bool work = false;
    for (std::size_t i = 0; i < queries.size(); ++i) {
        const auto& q = queries[i];
        auto& m = impl_->mesh(q.instance.key);
        if (!m.triangles) continue;
        work = true;
        if (q.use_snapshot) impl_->prepare_ground_snapshot(stream, q.instance);
        else impl_->prepare(stream, q.instance, true);
        auto& s = impl_->output(i, m.ground_walkers, true);
        impl_->ground_query.pipeline.record(
            stream, m.ground_walkers, q.use_snapshot ? m.ground_world : m.world,
            q.use_snapshot ? m.ground_bounds : m.bounds, s.data[0], m.indices, m.nodes, m.leaves,
            m.node_count, m.ground_walkers, q.probe[0], q.probe[1], q.probe[2], q.max_drop);
        impl_->reduce(stream, s, m.ground_walkers, impl_->reduce_ground);
    }
    if (work) {
        impl_->finish(stream);
        impl_->in_flight_uploads.clear();
    }
    for (std::size_t i = 0; i < queries.size(); ++i) {
        if (!impl_->mesh(queries[i].instance.key).triangles) continue;
        const auto r = impl_->read(i);
        result[i] = {r[0] > -huge, r[0], {r[1], r[2], r[3]}, static_cast<std::uint32_t>(r[4]), static_cast<std::uint32_t>(r[5])};
    }
    return result;
}
GpuCollisionPipeline::MeshMotionResult GpuCollisionPipeline::move_mesh(
    const Instance& moving, std::span<const Instance> obstacles, Point displacement, bool snap_to_ground,
    float turn, Point pivot, Point turn_axis) {
    return move_mesh_async(moving,obstacles,displacement,snap_to_ground,turn,pivot,turn_axis)->get();
}

Dispatch::Reply<GpuCollisionPipeline::MeshMotionResult> GpuCollisionPipeline::move_mesh_async(
    const Instance& moving, std::span<const Instance> obstacles, Point displacement, bool snap_to_ground,
    float turn, Point pivot, Point turn_axis) {
    GpuPerformance::Scope performance{"collision.mesh_motion"};
    impl_->usable(); validate_instance(moving); validate_point(displacement);
    validate_point(pivot); validate_point(turn_axis);
    const float axis_length=std::sqrt(turn_axis[0]*turn_axis[0]+turn_axis[1]*turn_axis[1]+turn_axis[2]*turn_axis[2]);
    if(!std::isfinite(turn) || std::abs(turn)>3.142f || std::abs(axis_length-1.f)>.0001f)
        throw std::invalid_argument("Invalid mesh turn");
    auto& a=impl_->mesh(moving.key);
    if(!a.triangles) throw std::invalid_argument("Moving mesh has no triangles");
    if(obstacles.empty()) { MeshMotionResult result{displacement}; result.turn=turn;
        auto ready = Dispatch::make_reply<MeshMotionResult>();
        ready->complete(result);
        return ready; }
    for(const auto& obstacle:obstacles) {
        validate_instance(obstacle); (void)impl_->mesh(obstacle.key);
        if(obstacle.key==moving.key) throw std::invalid_argument("Mesh motion self collision");
    }
    if(!impl_->mesh_sweep) impl_->mesh_sweep=std::make_unique<MeshSweepKernel>();
    if(turn!=0 && !impl_->mesh_turn) impl_->mesh_turn=std::make_unique<MeshSweepKernel>(true);
    if(!impl_->mesh_slide) impl_->mesh_slide=std::make_unique<MeshSlideKernel>();
    if(!impl_->reduce_sweep) impl_->reduce_sweep=std::make_unique<ReduceKernel>(Reduction::Sweep);
    if(!impl_->motion_state) {
        impl_->motion_state=buffer(48);
        impl_->motion_contact=buffer(record_size);
        impl_->motion_callback=buffer(24, /*host_visible=*/true);
    }
    const auto pages=(a.triangles+contact_page_size-1)/contact_page_size;
    if(obstacles.size()>4096 || std::uint64_t(pages)*obstacles.size()>max_items)
        throw std::invalid_argument("Too many mesh motion candidates");
    impl_->reserve_outputs(1,std::min(a.triangles,contact_page_size));
    impl_->contact_pages.ensure(static_cast<std::uint32_t>(pages*obstacles.size()));
    std::array<float,48> initial{};
    std::copy(displacement.begin(),displacement.end(),initial.begin()+3);
    std::copy(turn_axis.begin(),turn_axis.end(),initial.begin()+6);
    initial[19]=turn;
    std::copy(pivot.begin(),pivot.end(),initial.begin()+20);
    initial[15]=initial[16]=initial[17]=-1;
    initial[18]=displacement[1]<=0 ? (snap_to_ground ? -.12f : -.006f) : 0.f;
    auto staging=upload(std::span<const float>(initial));
    Impl::Recording recording{*impl_};
    auto stream=impl_->executor.stream();
    stream << staging.copyTo(impl_->motion_state,0,0,sizeof(initial));
    impl_->prepare(stream,moving,true);
    for(const auto& obstacle:obstacles) impl_->prepare(stream,obstacle,true);
    for(int pass=turn!=0 ? -1 : 0;pass<7;++pass) {
        const bool turning=pass<0;
        const auto iteration=static_cast<std::uint32_t>(std::max(0,pass));
        auto& s=impl_->output(0,std::min(a.triangles,contact_page_size));
        std::uint32_t page=0;
        for(std::size_t oi=0;oi<obstacles.size();++oi) {
            auto& b=impl_->mesh(obstacles[oi].key);
            auto& k=turning ? *impl_->mesh_turn : *impl_->mesh_sweep;
            for (std::uint32_t first = 0; first < a.triangles; first += contact_page_size) {
                const auto count = std::min(contact_page_size, a.triangles - first);
                k.pipeline.record(stream, count, a.world, b.world, b.bounds, impl_->motion_state, s.data[0],
                                  a.indices, b.indices, b.nodes, b.leaves, count, first, b.node_count,
                                  static_cast<std::uint32_t>(oi));
                impl_->reduce(stream,s,count,*impl_->reduce_sweep,&impl_->contact_pages.data[0],page++);
            }
        }
        impl_->reduce(stream,impl_->contact_pages,page,*impl_->reduce_sweep,&impl_->motion_contact);
        const auto snap = turning ? 2u : iteration == 6 ? 1u : 0u;
        impl_->mesh_slide->pipeline.record(stream, 1u, impl_->motion_state, impl_->motion_contact, iteration, snap);
    }
    // No per-contact, per-iteration, vertex, depth or image readbacks. This is
    // the single compact completion record used for the frontend callback.
    GpuPerformance::record_readback(24*sizeof(float));
    stream << impl_->motion_state.copyTo(impl_->motion_callback,0,0,24*sizeof(float));
    impl_->in_flight_uploads.push_back(staging);
    impl_->finish(stream,false);
    // A compact completion record is read on a worker. The mechanics thread
    // never waits for a rendering submission while holding scene/geometry locks.
    // Realtime 道：与资源导入等长任务隔离，避免完成回读被长任务推迟。
    return Dispatch::async(Corona::Concurrency::ThreadPool::instance(),
        Corona::Concurrency::TaskClass::Realtime,
        [receipt=impl_->last_receipt,buffer=impl_->motion_callback,
        uploads=std::move(impl_->in_flight_uploads)]() -> MeshMotionResult {
        Gpu::Queue::wait_completed(receipt);
        std::array<float,24> r{};
        if(!buffer.copyToData(std::span(r)))throw std::runtime_error("Mesh motion callback transfer failed");
        return {{r[0],r[1],r[2]},{r[12],r[13],r[14]},r[9]>0,r[10]>0,r[11]>0,
            static_cast<int>(r[15]),static_cast<int>(r[16]),static_cast<int>(r[17]),r[23]};
    });
}

void GpuCollisionPipeline::retain(std::span<const std::uint64_t> keys) {
    impl_->usable();
    const std::unordered_set<std::uint64_t> active(keys.begin(), keys.end());
    std::erase_if(impl_->meshes, [&](const auto& entry) { return !active.contains(entry.first); });
    std::erase_if(impl_->models, [](const auto& entry) { return entry.second.expired(); });
    std::erase_if(impl_->contact_cache, [&](const auto& entry) {
        return !active.contains(entry.first.first) || !active.contains(entry.first.second);
    });
    if (impl_->meshes.empty()) {
        impl_->scratch.clear();
        impl_->working = {};
        impl_->ground_working = {};
    }
}
}  // namespace Corona::Systems
