//
// Created by Z on 2025/12/13.
//

#include "geometry.h"
#include "alpha_sampler.h"
#include "instance_handles.h"
#include "software_pose.h"
#include <cmath>
#include <limits>
#include "dsl/arguments/software_scene.h"
#include "dsl/arguments/software_clipmap.h"
#include "dsl/arguments/software_dynamic.h"
#include "dsl/arguments/alpha_coverage.h"
#include "generator/slang/software_trace_config.h"
#include "math/ktm_bridge.h"
#include "math/half.h"
#include "math/transform.h"
#include "scene.h"
#include "base/scattering/medium.h"
#include "base/scattering/material.h"
#include "base/shader_graph/shader_node.h"
#include <bit>
#include "pipeline.h"
#include <algorithm>
#include <cstring>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

namespace vision {
using namespace ocarina;

namespace sdf {
static thread_local std::span<const CompletedPose> current_poses;
PoseScope::PoseScope(std::span<const CompletedPose> poses) noexcept : previous_(current_poses) {
    current_poses = poses;
}
PoseScope::~PoseScope() { current_poses = previous_; }
}// namespace sdf

GeometryGpuResource::~GeometryGpuResource() {
    MaterialLut::release_scene_luts(bindless_array_);
}

namespace {

vector<uint> collect_instance_mesh_ids(const GeometryData &data) {
    vector<uint> mesh_ids;
    const auto &instances = data.instances().host_buffer();
    mesh_ids.reserve(instances.size());
    for (const auto &inst : instances) {
        mesh_ids.push_back(inst.mesh_id);
    }
    return mesh_ids;
}

bool can_update_tlas(const GeometryData &data, const vector<uint> &accel_mesh_ids, const GeometryAccel &accel) {
    const auto &instances = data.instances().host_buffer();
    if (instances.empty()) {
        return false;
    }
    if (accel.mesh_num() != instances.size() || accel_mesh_ids.size() != instances.size()) {
        return false;
    }
    for (uint i = 0; i < instances.size(); ++i) {
        if (instances[i].mesh_id != accel_mesh_ids[i]) {
            return false;
        }
    }
    return true;
}

uint64_t uploaded_mesh_key(const Mesh &mesh) {
    // Mesh::hash() is a cached registry key. In-place edits can change the
    // uploaded bytes without invalidating it, even when both counts match.
    const auto &vertices = mesh.vertices();
    const auto &triangles = mesh.triangles();
    const auto seed = xxh3_hash64(vertices.data(), vertices.size() * sizeof(Vertex), Hash64::default_seed);
    return xxh3_hash64(triangles.data(), triangles.size() * sizeof(Triangle), seed);
}

bool same_transform(const float4x4 &a, const float4x4 &b) {
    for (uint c = 0; c < 4; ++c)
        if (!all(a[c] == b[c])) return false;
    return true;
}

#include "software_pose.inl"

// Baked indices never change. The current instance table may be compacted,
// reordered or replaced while a recorded trace still holds the old table.
struct ClipmapScene {
    struct Stationary {
        uint64_t key;
        uint slot;
        float4x4 transform;
    };
    // Keep at most one filtered version alongside the clean bake. An object
    // temporarily returning to its original slot can reuse either version.
    ocarina::Accel original, filtered;
    std::vector<Stationary> stationary;
    // Empty for the identity mapping. Removed bake slots map to InvalidUI32.
    std::vector<uint> detached, remap;
    std::vector<ocarina::detail::DynamicGrid> grids;
    using Parts = std::vector<const Mesh *>;
    std::vector<std::shared_ptr<const Parts>> groups;
    std::vector<optional<uint64_t>> uploaded_keys;
    struct PoseSlot {
        HardwareBuffer vertices;
        uint64_t triangles;
        size_t slot;
        uint bind_offset;
    };
    using PoseSlots = std::unordered_map<const Mesh *, PoseSlot>;
    std::shared_ptr<const PoseSlots> poses;
    uint64_t layout_revision{};
    std::unordered_map<uint, BuiltPose> fields;

    // GPU position bounds are already part of the completed skinning
    // result. The ordinary writable-vertex path supplies no such hint.
    struct Plan {
        const ClipmapScene &old;
        ClipmapScene &next;
        bool refit;
        std::unordered_map<const Mesh *, const sdf::CompletedPose *> imported;
        std::unordered_map<uint64_t, uint> previous, shared, shapes;
        std::vector<std::vector<uint32_t>> masks;
        std::vector<PoseUpdate> updates;

        Plan(const ClipmapScene &old, ClipmapScene &next, bool refit)
            : old(old), next(next), refit(refit) {
            for (const auto &item : sdf::current_poses)
                if (item.matrices) imported.emplace(item.mesh, &item);
            if (!refit) next.fields.clear();
            if (imported.empty() || !refit) return;
            for (const auto &[id, pose] : old.fields)
                if (old.grids[id].data) previous.emplace(pose.key, id);
        }

        // reset_gpu_buffers assigns a common bind range only after exact
        // vertex comparison. Within that layout just verify the topology.
        [[nodiscard]] bool same_shape(const Parts &a, const Parts &b) const {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); ++i) {
                if (a[i] == b[i]) continue;
                const auto &x = next.poses->at(a[i]), &y = next.poses->at(b[i]);
                const auto &t = a[i]->triangles(), &u = b[i]->triangles();
                if (x.bind_offset != y.bind_offset || x.bind_offset == InvalidUI32 ||
                    t.size() != u.size() || std::memcmp(t.data(), u.data(), t.size() * sizeof(Triangle)) != 0)
                    return false;
            }
            return true;
        }

        bool schedule(uint id, const Mesh *mesh, std::vector<std::pair<uint, uint>> &copies, PoseUpdate &hint) {
            next.fields.erase(id);
            if (imported.empty() || !imported.contains(mesh)) return false;
            std::vector<const Mesh *> parts;
            if (next.groups[id]) parts = *next.groups[id];
            else parts.push_back(mesh);
            BuiltPose pose{};
            pose.matrices = imported.at(mesh)->matrices;
            pose.lower.fill(std::numeric_limits<float>::max());
            pose.upper.fill(std::numeric_limits<float>::lowest());
            for (const auto *part : parts) {
                auto it = imported.find(part);
                if (it == imported.end() || it->second->matrices != pose.matrices) return false;
                const auto &update = *it->second;
                for (uint k = 0; k < 3; ++k) {
                    if (!(update.lower[k] <= update.upper[k]) || !std::isfinite(update.upper[k] - update.lower[k]))
                        return false;
                    pose.lower[k] = std::min(pose.lower[k], update.lower[k]);
                    pose.upper[k] = std::max(pose.upper[k], update.upper[k]);
                }
            }
            const BuiltPose *prior = nullptr;
            if (refit && old.grids[id].data) {
                const auto it = old.fields.find(id);
                if (it != old.fields.end() && *it->second.members == parts &&
                    it->second.matrices->size() == pose.matrices->size()) prior = &it->second;
            }
            if (prior) {
                pose.shape = prior->shape;
                pose.members = prior->members;
            } else {
                // A crowd usually has one bind mesh and many private vertex
                // buffers. Build its bone-to-face lists only once per layout.
                const auto bones = pose.matrices->size();
                if (!next.poses) return false;
                uint64_t key = Hash64::default_seed ^ bones;
                for (const auto *part : parts) {
                    const auto it = next.poses->find(part);
                    if (it == next.poses->end()) return false;
                    const auto &slot = it->second;
                    key = xxh3_hash64(&slot.triangles, sizeof(slot.triangles), key ^ slot.bind_offset);
                }
                if (auto it = shapes.find(key); it != shapes.end()) {
                    const auto &other = next.fields.at(it->second);
                    if (bones == other.matrices->size() && same_shape(parts, *other.members))
                        pose.shape = other.shape;
                }
                if (!pose.shape) pose.shape = PoseShape::make(parts, bones, key);
                if (!pose.shape) return false;
                pose.members = std::make_shared<const Parts>(std::move(parts));
            }
            shapes.emplace(pose.shape->key, id);
            pose.key = pose.shape->key;
            for (const auto &joint : pose.shape->joints) {
                const auto &matrix = (*pose.matrices)[joint.index];
                pose.key = xxh3_hash64(matrix.data(), sizeof(matrix), pose.key);
            }
            if (auto it = shared.find(pose.key); it != shared.end()) {
                const auto &match = next.fields.at(it->second);
                if (pose.same_pose(match)) {
                    pose.lower = match.lower;
                    pose.upper = match.upper;
                    next.fields.emplace(id, std::move(pose));
                    copies.emplace_back(id, it->second);
                    return true;
                }
            }
            if (auto it = previous.find(pose.key); it != previous.end()) {
                const auto &match = old.fields.at(it->second);
                if (pose.same_pose(match)) {
                    pose.lower = match.lower;
                    pose.upper = match.upper;
                    next.grids[id] = old.grids[it->second];
                    shared.emplace(pose.key, id);
                    next.fields.emplace(id, std::move(pose));
                    return true;
                }
            }
            if (prior) {
                if (auto motion = pose.rigid_from(*prior)) {
                    auto &entry = next.fields.emplace(id, *prior).first->second;
                    entry.local_motion = motion;
                    next.grids[id] = old.grids[id];
                    return true;
                }
            }
            // Identical local poses can have different root transforms.
            // Use the actual immutable field as the reference pose.
            const auto peer = shapes.at(pose.shape->key);
            if (peer != id) {
                const auto &base = next.fields.at(peer);
                if (auto motion = pose.rigid_from(base)) {
                    auto &entry = next.fields.emplace(id, base).first->second;
                    entry.members = std::move(pose.members);
                    entry.local_motion = motion;
                    copies.emplace_back(id, peer);
                    return true;
                }
            }

            hint.bounded = true;
            if (prior && pose.mark(*prior, masks.emplace_back())) {
                pose.lower = prior->lower;
                pose.upper = prior->upper;
                hint.previous = &old.grids[id];
                hint.changed = masks.back();
            } else {
                // Keep a one-voxel allowance for local joint motion. The
                // longest axis sets the scale even for flat accessories.
                float span = 0.f;
                for (uint k = 0; k < 3; ++k) span = std::max(span, pose.upper[k] - pose.lower[k]);
                for (uint k = 0; k < 3; ++k) {
                    pose.lower[k] -= span / 80.f;
                    pose.upper[k] += span / 80.f;
                }
            }
            hint.lower = pose.lower;
            hint.upper = pose.upper;
            shared.emplace(pose.key, id);
            next.fields.emplace(id, std::move(pose));
            return false;
        }
    };


    void bake(const std::vector<Mesh *> &meshes, const std::vector<SoftwareInstance> &entries) {
        stationary.clear();
        detached.clear();
        remap.clear();
        original = filtered = {};
        for (uint i = 0; i < entries.size(); ++i) {
            const auto &entry = entries[i];
            if (entry.mesh < meshes.size())
                stationary.push_back({*uploaded_keys[entry.mesh], i, entry.transform});
        }
        if (stationary.empty()) return;
        // One empty mesh at the end preserves the original instance table
        // slots for skipped entries, including in the exterior triangle list.
        std::vector<SoftwareMeshData> cache(meshes.size() + 1);
        for (const auto &entry : entries) {
            if (entry.mesh == meshes.size() || !cache[entry.mesh].bytes.empty()) continue;
            const auto &mesh = *meshes[entry.mesh];
            std::vector<float3> positions;
            positions.reserve(mesh.vertices().size());
            for (const auto &vertex : mesh.vertices()) positions.push_back(vertex.position());
            cache[entry.mesh] = build_software_mesh(positions, mesh.triangles());
        }
        const auto layout = build_software_scene(cache, entries);
        if (layout.bytes.empty()) return;
        const std::vector<HardwareBuffer> buffers(cache.size());
        original = ocarina::Accel(layout, HardwareBuffer(layout.bytes, HardwareBuffer::Usage::StorageBuffer), buffers);
    }

    // A refit compares corresponding slots first. On a registry rebuild match
    // uploaded content and transform, consuming duplicates in table order.
    // New instances enter the precise overlay without rebaking the world.
    ocarina::Accel reconcile(const std::vector<Mesh *> &meshes, const std::vector<SoftwareInstance> &entries,
                             bool refit, std::vector<bool> &fixed, std::vector<HardwareExecutor::Command> &commands) {
        const auto empty = meshes.size();
        auto rebuild = [&] {
            for (size_t i = 0; i < entries.size(); ++i) fixed[i] = entries[i].mesh != empty;
            bake(meshes, entries);
        };
        if (stationary.empty()) {
            if (!refit) rebuild();
            return original;
        }
        const auto matches = [&](const Stationary &entry, uint j) {
            if (j >= entries.size() || entries[j].mesh == empty) return false;
            const auto &other = entries[j];
            return uploaded_keys[other.mesh] == entry.key && same_transform(other.transform, entry.transform);
        };
        size_t matched = 0, count = 0;
        std::vector<uint> next_map(stationary.back().slot + 1u, InvalidUI32);
        auto bind = [&](const Stationary &entry, uint j) {
            fixed[j] = true;
            next_map[entry.slot] = j;
            ++matched;
        };
        if (refit) {
            // The usual pose tick keeps all static slots. Verify them without
            // hashing any transforms or constructing a world-space index.
            for (const auto &entry : stationary) {
                const auto j = remap.empty() ? entry.slot : remap[entry.slot];
                if (matches(entry, j)) bind(entry, j);
            }
        }
        if (matched != stationary.size()) {
            // A registry rebuild while an object is hidden or in flight
            // loses its old slot. Look up only unclaimed candidates so a
            // later transform-only refit can still recover the baked record.
            const auto token = [](uint64_t key, const float4x4 &transform) {
                return xxh3_hash64(&transform, sizeof(transform), key);
            };
            std::unordered_map<uint64_t, std::vector<uint>> candidates;
            for (auto j = entries.size(); j-- > 0;) {
                const auto &entry = entries[j];
                if (entry.mesh == empty || fixed[j]) continue;
                ++count;
                candidates[token(*uploaded_keys[entry.mesh], entry.transform)].push_back(uint(j));
            }
            for (const auto &entry : stationary) {
                if (next_map[entry.slot] != InvalidUI32) continue;
                auto it = candidates.find(token(entry.key, entry.transform));
                if (it != candidates.end() && !it->second.empty() && matches(entry, it->second.back())) {
                    bind(entry, it->second.back());
                    it->second.pop_back();
                }
            }
        }
        // Bound the size of the overlay after wholesale scene changes or
        // sustained static streaming. Skeletal instances never trigger this.
        if (!refit && count && (!matched || count - matched >= std::max<size_t>(32, matched))) {
            rebuild();
            return original;
        }
        std::vector<uint> next_removed;
        bool identity = true;
        for (const auto &entry : stationary) {
            const auto j = next_map[entry.slot];
            identity &= j == entry.slot;
            if (j == InvalidUI32) next_removed.push_back(entry.slot);
        }
        if (identity) remap.clear();
        else remap = std::move(next_map);
        if (next_removed.empty()) return original;
        if (!matched) return {};
        if (next_removed != detached) {
            if (!detached.empty() &&
                std::includes(next_removed.begin(), next_removed.end(), detached.begin(), detached.end())) {
                // Preserve the current camera windows when a second object
                // starts moving. Only its footprint needs to be refreshed.
                std::vector<uint> delta;
                std::set_difference(next_removed.begin(), next_removed.end(), detached.begin(), detached.end(),
                                    std::back_inserter(delta));
                filtered = ocarina::detail::detach_static_instances(filtered, delta, commands);
            } else {
                filtered = ocarina::detail::detach_static_instances(original, next_removed, commands);
            }
            detached = std::move(next_removed);
        }
        return filtered;
    }
};

}// namespace

struct GeometryAccel::State {
    using Native = ::RayTracePipeline<>::AccelerationStructure;
    std::vector<Native> hardware_meshes;
    std::unordered_map<uint64_t, size_t> static_mesh_slots;
    Native tlas;
    std::vector<SoftwareMeshData> software_meshes;
    std::vector<HardwareBuffer> software_buffers;
    ClipmapScene clip;
    std::shared_ptr<ocarina::Accel> current = std::make_shared<ocarina::Accel>();
    std::shared_ptr<ocarina::detail::AlphaCoverage> coverage = std::make_shared<ocarina::detail::AlphaCoverage>();
    size_t instances{}, vertices{}, triangles{};
};

GeometryAccel::GeometryAccel()
    : state_(std::make_unique<State>()),
      binding_(ocarina::detail::resource_block(uint64_t{}, [scene = state_->current, coverage = state_->coverage](
          ocarina::detail::Parameters &params, ocarina::detail::Target target, uint32_t offset, ocarina::Usage usage) {
          // Accel captures one immutable version. Only defer selection of that
          // version, leaving the actual hardware/software encoding to Horizon.
          coverage->bind(scene->memory_block(), params, target, offset, usage);
      })) {}

GeometryAccel::~GeometryAccel() = default;

void GeometryAccel::prepare_view(Stream &stream, float3 eye) const {
    // Display submits and retires each view in order. Keep updates on the
    // same stream as the trace passes so a camera roll needs no CPU fence.
    // View contexts in one pipeline share a stream but have independent
    // renderers. The cache uses the address only as an opaque residency key.
    const auto pipeline = Global::instance().pipeline_shared();
    const auto view = pipeline ? reinterpret_cast<uintptr_t>(&pipeline->renderer())
                               : reinterpret_cast<uintptr_t>(&stream);
    auto update = ocarina::detail::update_clipmap_view(*state_->current, eye, view);
    for (auto &command : update.commands) stream << std::move(command);
}

const ocarina::Expression *GeometryAccel::expression() const noexcept {
    return Function::current()->get_captured_resource(Type::of<ocarina::Accel>(),
        Variable::Tag::ACCEL, binding_).expression();
}

TriangleHitVar GeometryAccel::trace_closest(const RayVar &ray) const noexcept {
    return ocarina::make_expr<ocarina::Accel>(expression()).trace_closest(ray);
}

TriangleHitVar GeometryAccel::trace_closest(const RayVar &ray, Float &distance) const noexcept {
    return ocarina::make_expr<ocarina::Accel>(expression()).trace_closest(ray, distance);
}

Bool GeometryAccel::trace_occlusion(const RayVar &ray) const noexcept {
    return ocarina::make_expr<ocarina::Accel>(expression()).trace_occlusion(ray);
}

size_t GeometryAccel::mesh_num() const noexcept { return state_->instances; }
size_t GeometryAccel::vertex_num() const noexcept { return state_->vertices; }
size_t GeometryAccel::triangle_num() const noexcept { return state_->triangles; }

void GeometryAccel::clear() {
    auto &s = *state_;
    *s.current = ocarina::Accel{};
    s.tlas = {};
    s.hardware_meshes.clear();
    s.static_mesh_slots.clear();
    s.software_meshes.clear();
    s.software_buffers.clear();
    s.clip = {};
    s.instances = s.vertices = s.triangles = 0;
}

void GeometryAccel::build(GeometryData &data, Stream &stream, const vector<bool> *dirty_meshes) {
    const auto &instances = data.instances().host_buffer();
    if (instances.empty()) {
        clear();
        return;
    }
    auto &s = *state_;
    const bool software = data.device().software_trace();
    const bool clipmap = software && ocarina::detail::software_clipmap_enabled();
    // All native scene builds allow update and bind a valid BLAS per slot.
    // Replacing a BLAS is legal as long as the instance count stays fixed.
    const bool update_tlas = s.instances == instances.size() && !s.hardware_meshes.empty();
    const auto mesh_count = data.mesh_handles().host_buffer().size();
    const bool refit = dirty_meshes && s.instances == instances.size() &&
        (clipmap ? s.clip.layout_revision == data.instance_layout_revision() && mesh_count == s.clip.grids.size()
                 : mesh_count == (software ? s.software_meshes.size() : s.hardware_meshes.size()));

    // Multiple instances of the same geometry share one BLAS. Mesh indices
    // address the registry, while traversal returns the instance table index.
    std::vector<Mesh *> meshes(mesh_count);
    data.for_each_mesh([&](Mesh *mesh, uint i) {
        if (i < meshes.size()) meshes[i] = mesh;
        // A compute writer can bypass GPUMesh's upload helpers.
        if (dirty_meshes && i < dirty_meshes->size() && (*dirty_meshes)[i]) mesh->uploaded_key_.reset();
    });
    std::vector<bool> rebuild(mesh_count);
    size_t vertices = 0, triangles = 0;
    for (const auto &inst : instances) {
        auto *mesh = meshes.at(inst.mesh_id);
        if (!mesh || mesh->vertices().empty() || mesh->triangles().empty())
            throw std::invalid_argument("Vision acceleration requires a nonempty triangle mesh");
        vertices += mesh->vertices().size();
        triangles += mesh->triangles().size();
        rebuild[inst.mesh_id] = !refit || (!dirty_meshes->empty() && dirty_meshes->at(inst.mesh_id));
    }

    if (clipmap) {
        // Stage the new snapshot separately. Encoded traces can still hold the
        // preceding grid version while the source mesh buffers are overwritten.
        auto clip = s.clip;
        clip.layout_revision = data.instance_layout_revision();
        std::unordered_map<uint64_t, size_t> cached;
        if (!refit) {
            // A full upload may renumber the mesh registry. Only share
            // immutable snapshots whose uploaded bytes are known.
            for (size_t i = 0; i < clip.grids.size(); ++i)
                if (clip.grids[i].data && clip.uploaded_keys[i]) cached.emplace(*clip.uploaded_keys[i], i);
            clip.grids.assign(mesh_count, {});
            clip.groups.assign(mesh_count, {});
            clip.uploaded_keys.assign(mesh_count, {});
            // The bridge supplies a full dirty mask when publishing completed
            // poses with a new registry. A paused actor keeps the same writable
            // buffer, but may have been assigned a different mesh index. Only
            // reuse its immutable grid after checking the index upload too.
            ClipmapScene::PoseSlots poses;
            for (size_t i = 0; i < mesh_count; ++i) {
                const auto *mesh = meshes[i];
                if (!mesh || !mesh->skinning_palette()) continue;
                const auto &triangles = mesh->triangles();
                const auto key = xxh3_hash64(triangles.data(), triangles.size() * sizeof(Triangle), Hash64::default_seed);
                const auto vertices = mesh->vertex_buffer().view().native();
                const auto &offsets = data.skinning_vertex_offsets();
                const auto bind = i < offsets.size() ? offsets[i] : InvalidUI32;
                poses.emplace(mesh, ClipmapScene::PoseSlot{vertices, key, i, bind});
                if (!clip.poses || !mesh->deformed_bounds() || !dirty_meshes || dirty_meshes->size() != mesh_count ||
                    (*dirty_meshes)[i]) continue;
                auto it = clip.poses->find(mesh);
                if (it == clip.poses->end()) continue;
                const auto &old = it->second;
                // A rigidly reused pose depends on a transient field-to-mesh
                // transform. After registry edits rebuild that uncommon case
                // from its actual, already deformed vertices.
                auto stamp = s.clip.fields.find(uint(old.slot));
                if (stamp != s.clip.fields.end() && stamp->second.local_motion) continue;
                if (old.vertices == vertices && old.triangles == key && !s.clip.uploaded_keys[old.slot]) {
                    clip.grids[i] = s.clip.grids[old.slot];
                    clip.groups[i] = s.clip.groups[old.slot];
                }
            }
            clip.poses = poses.empty() ? nullptr : std::make_shared<const ClipmapScene::PoseSlots>(std::move(poses));
        }
        for (size_t i = 0; i < mesh_count; ++i) {
            if (!meshes[i]) continue;
            const auto &uploaded = meshes[i]->uploaded_key_;
            const bool dirty = refit && i < dirty_meshes->size() && (*dirty_meshes)[i];
            // A writable view can clear the fingerprint without a write.
            // Confirmed GPU writes invalidate the cached CPU key and grid.
            if (dirty || (uploaded && uploaded != clip.uploaded_keys[i])) {
                clip.fields.erase(uint(i));
                clip.uploaded_keys[i] = uploaded;
                clip.grids[i] = {};
                clip.groups[i].reset();
                if (!refit && uploaded) {
                    const auto it = cached.find(*uploaded);
                    if (it != cached.end()) clip.grids[i] = s.clip.grids[it->second];
                }
            }
        }

        const auto empty = ocarina::detail::checked_dimension(mesh_count);
        // Avoid allocating three camera levels for a tiny scene.
        const bool compact = instances.size() <= 8 && triangles <= 32;
        std::vector<HardwareExecutor::Command> commands;
        std::vector<SoftwareInstance> entries;
        entries.reserve(instances.size());
        for (size_t i = 0; i < instances.size(); ++i) {
            const auto &inst = instances[i];
            const auto id = inst.mesh_id;
            const auto &mesh = *meshes[id];
            // Emitters get their own field with continuous coordinates.
            const bool eligible = !compact && data.instance_mask(i) && clip.uploaded_keys[id] &&
                                  inst.light_id == InvalidUI32 && !mesh.deformable() && !mesh.deformed_bounds();
            entries.push_back({eligible ? id : empty, inst.o2w()});
        }
        std::vector<bool> fixed(entries.size());
        const auto background = clip.reconcile(meshes, entries, refit, fixed, commands);
        using Source = ocarina::detail::DynamicGridSource;
        const auto source = [&](uint id) {
            const auto &mesh = *meshes[id];
            return Source{mesh.vertex_buffer().view().native(), mesh.triangle_buffer().view().native(),
                          ocarina::detail::checked_dimension(mesh.vertices().size()),
                          ocarina::detail::checked_dimension(mesh.triangles().size()),
                          sizeof(Vertex), ocarina::detail::checked_dimension(Vertex::pos_offset()), sizeof(Triangle),
                          mesh.skinning_palette().get()};
        };
        // Merge parts of one animated pose only in a common local frame.
        // Revalidate ordered membership after any visibility or layout edit.
        struct Actor {
            std::vector<uint> instances;
            std::vector<Source> extra;
            std::vector<ocarina::detail::FieldRange> ranges;
        };
        std::unordered_map<const void *, Actor> actors;
        std::vector<uint> copies_per_mesh(mesh_count);
        for (uint i = 0; i < instances.size(); ++i) {
            if (fixed[i] || !data.instance_mask(i)) continue;
            const auto id = instances[i].mesh_id;
            ++copies_per_mesh[id];
            const auto &palette = meshes[id]->skinning_palette();
            if (palette && !clip.uploaded_keys[id]) actors[palette.get()].instances.push_back(i);
        }
        std::vector<Actor *> grouped(mesh_count);
        for (auto &[_, actor] : actors) {
            if (actor.instances.size() < 2 || actor.instances.size() > 128) continue;
            const auto first = actor.instances.front();
            if (std::any_of(actor.instances.begin(), actor.instances.end(), [&](uint i) {
                return copies_per_mesh[instances[i].mesh_id] != 1 ||
                       !same_transform(entries[first].transform, entries[i].transform);
            })) continue;
            size_t total = 0;
            for (auto i : actor.instances) total += meshes[instances[i].mesh_id]->triangles().size();
            if (total > 0x1000000u) continue;
            auto group = clip.groups[instances[first].mesh_id];
            bool reuse = group && group->size() == actor.instances.size();
            uint end = 0;
            for (auto i : actor.instances) {
                const auto id = instances[i].mesh_id;
                grouped[id] = &actor;
                reuse = reuse && clip.grids[id].data && group == clip.groups[id] &&
                        (*group)[actor.ranges.size()] == meshes[id];
                end += uint(meshes[id]->triangles().size());
                actor.ranges.push_back({end, i});
            }
            if (!reuse) {
                auto parts = std::make_shared<ClipmapScene::Parts>();
                for (auto i : actor.instances) {
                    const auto id = instances[i].mesh_id;
                    parts->push_back(meshes[id]);
                    clip.fields.erase(id);
                    clip.grids[id] = {};
                    clip.groups[id] = parts;
                    if (i != first) actor.extra.push_back(source(id));
                }
            }
        }
        for (size_t id = 0; id < mesh_count; ++id) {
            if (!grouped[id] && clip.groups[id]) {
                clip.groups[id].reset();
                clip.fields.erase(uint(id));
                clip.grids[id] = {};
            }
        }
        std::vector<Source> sources;
        ClipmapScene::Plan plan{s.clip, clip, refit};
        std::vector<uint> pending;
        std::vector<bool> queued(mesh_count);
        // Newly created characters often have the same bind pose. Share only
        // immutable snapshots of known uploads, never writable vertex buffers.
        // A later skinning write invalidates just that character's key.
        std::unordered_map<uint64_t, uint> shared;
        std::vector<std::pair<uint, uint>> copies;
        for (size_t i = 0; i < instances.size(); ++i) {
            if (fixed[i] || !data.instance_mask(i)) continue;
            const auto id = instances[i].mesh_id;
            if (clip.grids[id].data || queued[id]) continue;
            queued[id] = true;
            if (auto *actor = grouped[id]; actor && actor->instances.front() != i) {
                clip.fields.erase(id);
                copies.emplace_back(id, instances[actor->instances.front()].mesh_id);
                continue;
            }
            if (clip.uploaded_keys[id]) {
                auto [it, inserted] = shared.emplace(*clip.uploaded_keys[id], id);
                if (!inserted) {
                    copies.emplace_back(id, it->second);
                    continue;
                }
            }
            PoseUpdate hint{};
            if (plan.schedule(id, meshes[id], copies, hint)) continue;
            plan.updates.push_back(hint);
            pending.push_back(id);
            sources.push_back(source(id));
            if (grouped[id]) sources.back().parts = grouped[id]->extra;
        }
        auto batch = ocarina::detail::update_pose_grids(commands, sources, plan.updates);
        for (size_t i = 0; i < pending.size(); ++i) clip.grids[pending[i]] = std::move(batch[i]);
        for (const auto &[id, src] : copies) clip.grids[id] = clip.grids[src];
        std::vector<ocarina::detail::DynamicInstance> dynamic;
        for (size_t i = 0; i < instances.size(); ++i) {
            if (fixed[i] || !data.instance_mask(i)) continue;
            const auto id = instances[i].mesh_id;
            if (grouped[id] && grouped[id]->instances.front() != i) continue;
            auto transform = entries[i].transform;
            if (const auto it = clip.fields.find(id); it != clip.fields.end()) {
                if (it->second.local_motion) transform = transform * *it->second.local_motion;
            }
            dynamic.push_back({clip.grids[id], ocarina::detail::checked_dimension(i), transform});
            if (grouped[id]) dynamic.back().ranges = grouped[id]->ranges;
        }
        auto next = ocarina::detail::combine_dynamic(background, dynamic, commands, clip.remap);
        for (auto &command : commands) stream << std::move(command);
        // Scene resources can also be consumed by another view's stream.
        stream << synchronize() << commit();
        s.clip = std::move(clip);
        *s.current = std::move(next);
        s.instances = instances.size();
        s.vertices = vertices;
        s.triangles = triangles;
        return;
    }

    // A scene refresh can renumber meshes. Match BLAS by content, independently
    // of whether the previous TLAS can be used as an update source.
    decltype(s.static_mesh_slots) static_slots;
    if (!refit) {
        std::vector<State::Native> hardware;
        if (!software) hardware.resize(mesh_count);
        if (!software && !dirty_meshes) {
            static_slots.reserve(mesh_count);
            for (size_t i = 0; i < mesh_count; ++i) {
                if (!rebuild[i] || meshes[i]->deformable() || meshes[i]->deformed_bounds()) continue;
                // A direct buffer write can leave CPU and GPU data different.
                // Only a completed full upload provides a reliable key.
                if (!meshes[i]->uploaded_key_) continue;
                const auto key = *meshes[i]->uploaded_key_;
                static_slots.try_emplace(key, i);
                const auto old = s.static_mesh_slots.find(key);
                if (old == s.static_mesh_slots.end()) continue;
                hardware[i] = s.hardware_meshes[old->second];
                rebuild[i] = false;
            }
        }
        if (software) {
            clear();
            s.software_meshes.resize(mesh_count);
            s.software_buffers.resize(mesh_count);
        } else {
            s.static_mesh_slots.clear();
            s.hardware_meshes = std::move(hardware);
        }
    } else if (!dirty_meshes->empty()) {
        std::erase_if(s.static_mesh_slots, [&](const auto &slot) { return rebuild[slot.second]; });
    }

    ocarina::Accel next;
    auto next_tlas = s.tlas;
    if (software) {
        // Optional per-mesh SDF construction uses host geometry. Static meshes keep their CPU positions,
        // but the latest skinning result can exist only on the GPU. Batch those
        // readbacks, including a full rebuild of a previously deformed mesh.
        constexpr auto storage = HardwareBuffer::Usage::StorageBuffer;
        std::vector<HardwareBuffer> readbacks(mesh_count);
        bool needs_readback = false;
        for (size_t i = 0; i < mesh_count; ++i) {
            if (!rebuild[i]) continue;
            const auto &mesh = *meshes[i];
            if (!mesh.deformed_bounds() && !(refit && mesh.deformable())) continue;
            readbacks[i] = HardwareBuffer(ocarina::detail::checked_dimension(mesh.vertices().size()), sizeof(Vertex), storage);
            stream << mesh.vertex_buffer().view().native().copyTo(readbacks[i]);
            needs_readback = true;
        }
        if (needs_readback) stream << synchronize() << commit();
        for (size_t i = 0; i < mesh_count; ++i) {
            if (!rebuild[i]) continue;
            const auto &mesh = *meshes[i];
            std::vector<Vertex> deformed;
            const auto *source = mesh.vertices().data();
            if (readbacks[i]) {
                deformed.resize(mesh.vertices().size());
                if (!readbacks[i].copyToData(deformed.data(), deformed.size() * sizeof(Vertex)))
                    throw std::runtime_error("Failed to read deformed vertices for software tracing");
                source = deformed.data();
            }
            std::vector<float3> positions(mesh.vertices().size());
            for (size_t v = 0; v < positions.size(); ++v) positions[v] = source[v].position();
            auto &layout = s.software_meshes[i];
            layout = build_software_mesh(positions, mesh.triangles());
            s.software_buffers[i] = HardwareBuffer(layout.bytes, storage);
        }
        std::vector<SoftwareInstance> items;
        items.reserve(instances.size());
        for (const auto &inst : instances) items.push_back({inst.mesh_id, inst.o2w()});
        const auto layout = build_software_scene(s.software_meshes, items);
        next = ocarina::Accel(layout, HardwareBuffer(layout.bytes, storage), s.software_buffers);
    } else {
        size_t pending_blas = 0;
        for (size_t i = 0; i < mesh_count; ++i) {
            if (!rebuild[i]) continue;
            // Submit static BLAS in batches so the GPU can start while the CPU
            // prepares the next batch. The stream orders the TLAS after all BLAS.
            constexpr size_t batch_size = 64;
            if (!static_slots.empty() && pending_blas == batch_size) {
                stream << commit();
                pending_blas = 0;
            }
            ++pending_blas;
            const auto &mesh = *meshes[i];
            State::Native::TriangleRange range{};
            range.vertexOffset = Vertex::pos_offset();
            range.vertexStride = sizeof(Vertex);
            range.vertexCount = ocarina::detail::checked_dimension(mesh.vertices().size());
            range.indexCount = ocarina::detail::checked_dimension(mesh.triangles().size() * 3u);
            range.triangleStride = sizeof(Triangle);
            range.preferFastBuild = mesh.deformable();
            stream << s.hardware_meshes[i].build(mesh.vertex_buffer().view().native(),
                                                 mesh.triangle_buffer().view().native(), range);
        }
        std::vector<::RayTracePipeline<>::Instance> items;
        items.reserve(instances.size());
        for (size_t i = 0; i < instances.size(); ++i) {
            const auto &inst = instances[i];
            items.push_back({s.hardware_meshes[inst.mesh_id], ocarina::bridge::as_ktm(inst.o2w()),
                             static_cast<uint>(i), data.instance_mask(i)});
        }
        if (update_tlas) stream << next_tlas.update(items, s.tlas);
        else stream << next_tlas.build(items, true);
        next = ocarina::Accel(next_tlas);
    }
    stream << synchronize() << commit();
    if (!refit) s.static_mesh_slots = std::move(static_slots);
    s.tlas = std::move(next_tlas);
    *s.current = std::move(next);
    s.instances = instances.size();
    s.vertices = vertices;
    s.triangles = triangles;
}

GeometryData::GeometryData(Device &device, GpuBindlessArray &bindless) noexcept
    : device_(&device), bindless_array_(&bindless), instances_(bindless), mesh_handles_(bindless) {}

void GeometryData::add_instance(InstanceData instance, bool visible) noexcept {
    instances_.push_back(std::move(instance));
    instance_masks_.push_back(visible ? 0xff : 0);
}

void GeometryData::add_mesh_handle(MeshHandle handle) noexcept {
    mesh_handles_.push_back(handle);
}

void GeometryData::reset_gpu_buffers() noexcept {
    ++instance_layout_revision_;
    instances_.reset_device_buffer_immediately(device(), "Geometry::instances_");
    mesh_handles_.reset_device_buffer_immediately(device(), "Geometry::mesh_handles_");
    instances_.register_self();
    mesh_handles_.register_self();
    size_t count = 0;
    skinning_vertex_offsets_.assign(meshes_.size(), InvalidUI32);
    // Motion vectors use immutable bind positions and weights. Identical
    // characters can address the same range with independent palette bases.
    std::unordered_map<uint64_t, uint> bind_ranges;
    for_each_mesh([&](const Mesh *mesh, uint i) {
        if (!mesh->skinning_palette()) return;
        const auto &vertices = mesh->skinning_vertices();
        const auto size = vertices.size();
        OC_ERROR_IF(size != mesh->vertices().size(), "Invalid skinning vertex range");
        if (size && device().software_trace()) {
            const auto bytes = size * sizeof(SkinningVertex);
            const auto key = xxh3_hash64(vertices.data(), bytes, Hash64::default_seed);
            const auto [it, inserted] = bind_ranges.emplace(key, i);
            if (!inserted) {
                const auto &prior = meshes_[it->second]->skinning_vertices();
                if (prior.size() == size && std::memcmp(prior.data(), vertices.data(), bytes) == 0) {
                    skinning_vertex_offsets_[i] = skinning_vertex_offsets_[it->second];
                    return;
                }
            }
        }
        OC_ERROR_IF(size > InvalidUI32 - count, "Invalid skinning vertex range");
        skinning_vertex_offsets_[i] = static_cast<uint>(count);
        count += size;
    });
    skinning_vertices_ = device().create_buffer<SkinningVertex>(std::max(size_t{1}, count), "Skinning bind vertices");
    upload_skinning_vertices_ = count != 0;
}

void GeometryData::upload_instances(Stream &stream) noexcept {
    stream << instances_.upload();
    ++instance_upload_revision_;
}

void GeometryData::clear_host() noexcept {
    instances_.host_buffer().clear();
    instance_masks_.clear();
    mesh_handles_.host_buffer().clear();
}

void GeometryData::clear_all() noexcept {
    ++instance_layout_revision_;
    instances_.clear_all();
    instance_masks_.clear();
    mesh_handles_.clear_all();
    skinning_vertices_ = {};
    skinning_vertex_offsets_.clear();
    upload_skinning_vertices_ = false;
}

// mesh registry methods

bool GeometryData::contain_mesh(uint64_t hash) noexcept {
    auto iter = mesh_map_.find(hash);
    return iter != mesh_map_.cend();
}

SP<Mesh> GeometryData::register_mesh(SP<Mesh> mesh) noexcept {
    if (mesh->deformable()) {
        if (deformable_meshes_.try_emplace(mesh.get(), mesh).second) {
            mesh->update_data(device(), bindless_array());
            meshes_.push_back(mesh.get());
        }
        return mesh;
    }
    uint64_t hash = mesh->hash();
    if (!contain_mesh(hash)) {
        mesh->update_data(device(), bindless_array());
        mesh_map_.insert(make_pair(hash, mesh));
        meshes_.push_back(mesh.get());
    }
    return get_mesh(hash);
}

SP<Mesh> GeometryData::register_mesh(Mesh mesh) noexcept {
    if (mesh.deformable()) return register_mesh(make_shared<Mesh>(ocarina::move(mesh)));
    uint64_t hash = mesh.hash();
    if (!contain_mesh(hash)) {
        return register_mesh(make_shared<Mesh>(ocarina::move(mesh)));
    }
    return get_mesh(hash);
}

SP<const Mesh> GeometryData::get_mesh(uint64_t hash) const noexcept {
    if (auto iter = mesh_map_.find(hash);
        iter != mesh_map_.cend()) {
        return mesh_map_.at(hash);
    }
    return nullptr;
}

SP<Mesh> GeometryData::get_mesh(uint64_t hash) noexcept {
    if (auto iter = mesh_map_.find(hash);
        iter != mesh_map_.cend()) {
        return mesh_map_.at(hash);
    }
    return nullptr;
}

void GeometryData::upload(Stream &stream) noexcept {
    CommandBatch ret;
    std::vector<std::pair<Mesh *, uint64_t>> pending;
    const bool clipmap = device().software_trace() && ocarina::detail::software_clipmap_enabled();
    struct IndexUpload {
        const Mesh *source;
        HardwareBuffer staging;
    };
    std::unordered_map<uint64_t, IndexUpload> indices;
    size_t bind_end = 0;
    for_each_mesh([&](Mesh *mesh, uint i) {
        if (!mesh->deformed_bounds() && (!mesh->deformable() || clipmap)) {
            const auto key = uploaded_mesh_key(*mesh);
            if (!mesh->deformable() && mesh->uploaded_key_ == key) return;
            pending.emplace_back(mesh, key);
        }
        if (clipmap && mesh->skinning_palette() && !mesh->triangles().empty()) {
            // A crowd has one private index buffer per writable mesh. Share
            // only the immutable staging bytes within this upload batch.
            const auto &faces = mesh->triangles();
            const auto bytes = ocarina::detail::checked_dimension(faces.size() * sizeof(Triangle));
            const auto key = xxh3_hash64(faces.data(), bytes, Hash64::default_seed);
            const auto [it, first] = indices.try_emplace(key, IndexUpload{mesh, {}});
            auto &upload = it->second;
            if (first) upload.staging = HardwareBuffer::upload(bytes, faces.data());
            const auto &prior = upload.source->triangles();
            if (first || (prior.size() == faces.size() && std::memcmp(prior.data(), faces.data(), bytes) == 0)) {
                ret << upload.staging.copyTo(mesh->triangle_buffer().view().native(), 0, 0, bytes);
                if (!mesh->deformed_bounds()) ret << mesh->upload_vertices(mesh->vertices());
            } else {
                ret << mesh->upload();
            }
        } else {
            ret << mesh->upload();
        }
        if (upload_skinning_vertices_ && mesh->skinning_palette()) {
            const auto offset = skinning_vertex_offsets_.at(i);
            if (offset < bind_end) return; // Earlier mesh owns this bind range.
            const auto &vertices = mesh->skinning_vertices();
            ret << skinning_vertices_.view(offset, vertices.size()).upload(vertices.data());
            bind_end = offset + vertices.size();
        }
    });
    stream << std::move(ret) << mesh_handles_.upload();
    upload_instances(stream);
    stream << synchronize() << commit();
    for (const auto &[mesh, key] : pending) mesh->uploaded_key_ = key;
    upload_skinning_vertices_ = false;
}

void GeometryData::for_each_mesh(const std::function<void(Mesh *, uint)> &func) noexcept {
    for (uint i = 0; i < meshes_.size(); ++i) {
        func(meshes_[i], i);
    }
}

void GeometryData::for_each_mesh(const std::function<void(const Mesh *, uint)> &func) const noexcept {
    for (uint i = 0; i < meshes_.size(); ++i) {
        func(meshes_[i], i);
    }
}

void GeometryData::tidy_up_meshes() noexcept {
    for_each_mesh([&](Mesh *mesh, uint i) {
        mesh->set_index(i);
    });
}

void GeometryData::clear_meshes() noexcept {
    retain_static_meshes({});
}

void GeometryData::retain_static_meshes(const std::unordered_set<const Mesh *> &keep) noexcept {
    ++instance_layout_revision_;
    skinning_vertices_ = {};
    skinning_vertex_offsets_.clear();
    upload_skinning_vertices_ = false;
    // Remove obsolete bindings before registering additions. The instance and
    // mesh tables are regenerated, so surviving meshes can keep their GPU slots.
    // The importer can also retain an individual character's unchanged
    // bind geometry. Its writable allocation remains indexed by identity.
    std::erase_if(meshes_, [&](const Mesh *mesh) { return !keep.contains(mesh); });
    std::erase_if(mesh_map_, [&](const auto &entry) { return !keep.contains(entry.second.get()); });
    std::erase_if(deformable_meshes_, [&](const auto &entry) { return !keep.contains(entry.first); });
}

Geometry::Geometry() = default;

GeometryGpuResource::GeometryGpuResource(Device &device) noexcept
    : device_(&device),
      bindless_array_(device.create_bindless_array()),
      data_(device, bindless_array_) {}

void Geometry::init(Device &device) {
    bind_gpu_resource(make_shared<GeometryGpuResource>(device));
}

void Geometry::bind_gpu_resource(SP<GeometryGpuResource> resource) noexcept {
    gpu_resource_ = std::move(resource);
}

void Geometry::set_medium_boundaries(const vector<MediumBoundary> &boundaries) {
    vector<MediumBoundaryData> data;
    data.reserve(boundaries.size());
    for (const auto &boundary : boundaries) {
        auto world_to_object = inverse(boundary.object_to_world);
        for (uint column = 0; column < 4u; ++column) {
            for (uint row = 0; row < 4u; ++row) {
                if (!std::isfinite(boundary.object_to_world[column][row]) ||
                    !std::isfinite(world_to_object[column][row])) {
                    throw std::invalid_argument("Medium boundary requires a finite invertible transform");
                }
            }
        }
        const auto &matrix = boundary.object_to_world;
        const float volume = 8.f * std::abs(dot(cross(make_float3(matrix[0]), make_float3(matrix[1])), make_float3(matrix[2])));
        data.push_back({world_to_object, boundary.inside, boundary.outside, volume});
    }
    medium_boundaries_.set_host(std::move(data));
    medium_boundaries_.reset_device_buffer_immediately(gpu_resource_->device(), "PT null medium boundaries");
    if (!medium_boundaries_.empty()) medium_boundaries_.upload_immediately();
}

#include "alpha_coverage.inl"

void Geometry::update_instances(const vector<SP<ShapeInstance>> &instances) {
    gpu_resource_->accel().state_->coverage->update(instances.size(), collect_alpha_coverage(instances));
    detail::refresh_instance_handles(gpu_resource_->data(), instances);
}

void Geometry::update_accel(Stream &stream) {
    TIMER(update_accel);
    auto &resource = *gpu_resource_;
    resource.record_visibility_change();
    auto &geometry_data = resource.data();
    auto &accel = resource.accel();
    auto &accel_mesh_ids = resource.accel_mesh_ids();
    vector<uint> current_mesh_ids = collect_instance_mesh_ids(geometry_data);
    if (geometry_data.instances().empty()) {
        if (!accel_mesh_ids.empty()) resource.record_build();
        accel.clear();
        accel_mesh_ids.clear();
        return;
    }
    if (!can_update_tlas(geometry_data, accel_mesh_ids, accel)) {
        accel.build(geometry_data, stream);
        resource.record_build();
        accel_mesh_ids = ocarina::move(current_mesh_ids);
        return;
    }

    const vector<bool> transforms_only;
    accel.build(geometry_data, stream, &transforms_only);
    accel_mesh_ids = ocarina::move(current_mesh_ids);
}

void Geometry::update_dynamic_geometry(Stream &stream, const vector<bool> &dirty_meshes, bool transforms_changed) {
    if (dirty_meshes.empty() && !transforms_changed) return;
    auto &resource = *gpu_resource_;
    // After a layout change, publish the first completed poses directly.
    // Record the same membership and history boundary as build_accel().
    const bool publish = resource.device().software_trace() && ocarina::detail::software_clipmap_enabled() &&
                         resource.accel().state_->clip.layout_revision != resource.data().instance_layout_revision();
    if (transforms_changed) resource.data().upload_instances(stream);
    resource.accel().build(resource.data(), stream, &dirty_meshes);
    if (publish) {
        resource.accel_mesh_ids() = collect_instance_mesh_ids(resource.data());
        resource.record_build();
    }
    resource.record_visibility_change();
}

void Geometry::build_accel(Stream &stream) {
    TIMER(build_accel);
    auto &resource = *gpu_resource_;
    resource.record_visibility_change();
    resource.accel().build(resource.data(), stream);
    resource.accel_mesh_ids() = collect_instance_mesh_ids(resource.data());
    resource.record_build();
}

void Geometry::reset_device_buffer() {
    gpu_resource_->data().reset_gpu_buffers();
}

void Geometry::upload(Stream &stream) {
    gpu_resource_->data().upload(stream);
}

void Geometry::upload_bindless_array(Stream &stream) {
    // Horizon encodes current bindless slots at dispatch. Complete preceding
    // mesh uploads before other views start reading this shared geometry.
    stream << synchronize() << commit();
}

void Geometry::clear() noexcept {
    medium_boundaries_.clear_all();
    if (!gpu_resource_) {
        return;
    }
    gpu_resource_->record_visibility_change();
    gpu_resource_->data().clear_all();
    gpu_resource_->accel().state_->coverage->update(0, {});
    gpu_resource_->accel().clear();
    gpu_resource_->accel_mesh_ids().clear();
}

Interaction Geometry::compute_surface_interaction(const TriangleHitVar &hit, bool is_complete) const noexcept {
    Interaction it{process_mediums_};
    it.prim_id = hit.prim_id;
    Var inst = data()->instances().read(hit.inst_id);
    it.inst_id = hit.inst_id;
    Var mesh = data()->mesh_handles().read(inst.mesh_id);
    auto o2w = Transform(inst->o2w());
    Var tri = get_triangle(mesh.triangle_buffer, hit.prim_id);
    auto [v0, v1, v2] = get_vertices(mesh.vertex_buffer, tri);
    it.set_light(inst.light_id);
    it.set_material(inst.mat_id);
    it.set_medium(inst.inside_medium, inst.outside_medium, inst.medium_transition != 0u);
    
    outline("Geometry::compute_surface_interaction", [&] {
        comment("compute pos");
        Var p0 = o2w.apply_point(v0->position());
        Var p1 = o2w.apply_point(v1->position());
        Var p2 = o2w.apply_point(v2->position());
        Float3 pos = hit->triangle_lerp(p0, p1, p2);
        it.pos = pos;

        Frame<Float3> frame;

        comment("compute geometry uvn");
        Float3 dp02 = p0 - p2;
        Float3 dp12 = p1 - p2;
        Float3 ng_un = cross(dp02, dp12);
        Float3 normal = hit->triangle_lerp(v0->normal(), v1->normal(), v2->normal());
        // Authored emitter normals define the emitting hemisphere. Mirrored
        // instances (and imported meshes with opposing winding) can reverse the
        // cross product. Keep hit evaluation and area-light sampling consistent;
        // the latter uses this function with is_complete=false as well.
        $if(it.has_emission() && !is_zero(normal)) {
            ng_un = select(dot(ng_un, o2w.apply_normal(normal)) < 0.f, -ng_un, ng_un);
        };
        it.prim_area = 0.5f * length(ng_un);
        Float2 duv02 = v0->tex_coord() - v2->tex_coord();
        Float2 duv12 = v1->tex_coord() - v2->tex_coord();
        Float det = duv02[0] * duv12[1] - duv02[1] * duv12[0];
        Bool degenerate_uv = abs(det) < float(1e-8);
        if (is_complete) {
            Float3 dp_du, dp_dv;
            $if(!degenerate_uv) {
                Float inv_det = 1 / det;
                dp_du = normalize((duv12[1] * dp02 - duv02[1] * dp12) * inv_det);
                dp_dv = normalize((-duv12[0] * dp02 + duv02[0] * dp12) * inv_det);
            }
            $else {
                dp_du = normalize(p1 - p0);
                dp_dv = normalize(p2 - p0);
            };
            frame.set(dp_du, dp_dv, normalize(ng_un));
        } else {
            frame.set(dp02, dp12, normalize(ng_un));
        }

        if (is_complete) {
            comment("compute shading uvn");
            Float3 dn_du, dn_dv;
            it.shading.set_frame(frame);
            it.ng_local = normal;
            $if(!is_zero(normal)) {
                Float3 ns = normalize(o2w.apply_normal(normal));
                it.shading.update(ns);
            };

            Float3 dn1 = v0->normal() - v2->normal();
            Float3 dn2 = v1->normal() - v2->normal();
            Float3 dn = cross(v2->normal() - v0->normal(),
                              v1->normal() - v0->normal());

            $if(degenerate_uv) {
                $if(length_squared(dn) > 0.f) {
                    dn_du = make_float3(0.f);
                    dn_dv = make_float3(0.f);
                }
                $else {
                    coordinate_system(dn, dn_du, dn_dv);
                };
            }
            $else {
                Float inv_det = 1 / det;
                dn_du = (duv12[1] * dn1 - duv02[1] * dn2) * inv_det;
                dn_dv = (-duv12[0] * dn1 + duv02[0] * dn2) * inv_det;
            };
            it.shading.dn_du = dn_du;
            it.shading.dn_dv = dn_dv;
        }
        Float2 uv = hit->triangle_lerp(v0->tex_coord(), v1->tex_coord(), v2->tex_coord());
        it.uv = uv;
        it.ng = frame.z;
    });
    return it;
}

TriangleHitVar Geometry::trace_closest(const RayVar &ray) const noexcept {
    // No TLAS is built for an empty scene. Resolve that case while generating
    // the shader so it neither captures nor traces an unbuilt acceleration
    // structure. Topology changes recompile the scene's kernels.
    if (!gpu_resource_ || gpu_resource_->data().instances().empty()) {
        TriangleHitVar miss;
        miss.inst_id = InvalidUI32;
        miss.prim_id = InvalidUI32;
        miss.bary = make_float2(0.f);
        return miss;
    }
    return gpu_resource_->accel().trace_closest(ray);
}

Bool Geometry::trace_occlusion(const RayVar &ray) const noexcept {
    if (!gpu_resource_ || gpu_resource_->data().instances().empty()) {
        return Bool{false};
    }
    return gpu_resource_->accel().trace_occlusion(ray);
}

MediumBoundaryEvent Geometry::trace_medium_boundary(const RayVar &ray, const Float &cursor) const noexcept {
    MediumBoundaryEvent nearest{ray->t_max()};
    // A zero-trip DSL loop still generates its body. Keep an empty transport
    // view from capturing an unallocated GPU buffer while generating the AST.
    if (medium_boundaries_.host_buffer().empty()) return nearest;
    $for(Uint index = 0u; index < uint(medium_boundaries_.host_buffer().size()); ++index) {
        auto boundary = medium_boundaries_.read(index);
        Float3 origin = transform_point(boundary.world_to_object, ray->origin());
        Float3 direction = transform_vector(boundary.world_to_object, ray->direction());
        Float2 interval = medium_cube_interval(origin, direction);
        Bool entry = interval.x > cursor;
        Float t = select(entry, interval.x, interval.y);
        $if(interval.y > interval.x && t > cursor && t < nearest.t) {
            nearest.t = t;
            nearest.medium = select(entry, boundary.inside, boundary.outside);
            nearest.before = select(entry, boundary.outside, boundary.inside);
            nearest.hit = true;
        };
    };
    return nearest;
}

Uint Geometry::initial_medium(const Float3 &position, const Uint &fallback) const noexcept {
    if (medium_boundaries_.host_buffer().empty()) return fallback;
    // Classify position directly, including points for which a fixed probe ray
    // misses every cube. For nested regions, volume orders the inner/outer
    // interfaces independently of source order; disjoint exteriors must agree.
    Uint medium = fallback;
    Float inner_volume = 0.f, outer_volume = 0.f;
    Bool contained = false;
    $for(Uint index = 0u; index < uint(medium_boundaries_.host_buffer().size()); ++index) {
        auto boundary = medium_boundaries_.read(index);
        Float3 local = transform_point(boundary.world_to_object, position);
        Bool inside = abs(local.x) < 1.f && abs(local.y) < 1.f && abs(local.z) < 1.f;
        $if(boundary.volume > outer_volume) {
            outer_volume = boundary.volume;
            $if(!contained) { medium = boundary.outside; };
        };
        $if(inside && (!contained || boundary.volume < inner_volume)) {
            inner_volume = boundary.volume;
            medium = boundary.inside;
            contained = true;
        };
    };
    return medium;
}

TriangleHitVar Geometry::trace_transport(Scene &scene, TSampler &sampler, const SampledWavelengths &swl,
                                        RayState &rs, Interaction &it, SampledSpectrum &weight,
                                        Uint2 *medium_events) const noexcept {
    it = Interaction{true};
    TriangleHitVar hit = trace_closest(rs.ray);
    $if(hit->is_hit()) {
        // This overload also clamps rs.ray.t_max to the true surface distance,
        // so every free flight below ends at the nearer surface or boundary.
        it = compute_surface_interaction(hit, rs.ray);
    };
    Float cursor = 0.f;
    // A line crosses a convex cube at most twice. Keep the original ray origin
    // and advance an exact parameter cursor: no epsilon gaps, IOR changes or
    // duplicate boundary hits, and no consumption of scattering depth.
    $for(Uint segment_index = 0u; segment_index < uint(2u * medium_boundaries_.host_buffer().size() + 1u); ++segment_index) {
        auto boundary = trace_medium_boundary(rs.ray, cursor);
        RayState segment = rs;
        segment.ray = make_ray(rs.origin() + rs.direction() * cursor, rs.direction(), boundary.t - cursor);
        $if(segment.in_medium()) {
            scene.mediums().dispatch(segment.medium, [&](const Medium *medium) {
                weight *= medium->sample(segment, it, sampler, swl);
            });
        };
        $if(it.has_phase()) {
            if (medium_events) medium_events->y += 1u;
            $break;
        };
        $if(!boundary.hit) { $break; };
        if (medium_events) medium_events->x += 1u;
        rs.medium = boundary.medium;
        cursor = boundary.t;
    };
    it.set_incident_state(rs);
    return hit;
}

Bool Geometry::occluded(const Interaction &it, const Float3 &pos, RayState *rs) const noexcept {
    RayVar shadow_ray;
    if (rs) {
        *rs = it.spawn_ray_state_to(pos);
        shadow_ray = rs->ray;
    } else {
        shadow_ray = it.spawn_ray_to(pos);
    }
    return trace_occlusion(shadow_ray);
}

SampledSpectrum Geometry::Tr(Scene &scene, TSampler &sampler, const SampledWavelengths &swl,
                             const RayState &ray_state) const noexcept {
    SampledSpectrum ret{swl.dimension(), 1.f};
    if (scene.process_mediums()) {
        RayState segment = ray_state;
        Float cursor = 0.f;
        $for(Uint segment_index = 0u; segment_index < uint(2u * medium_boundaries_.host_buffer().size() + 1u); ++segment_index) {
            auto boundary = trace_medium_boundary(ray_state.ray, cursor);
            segment.ray = make_ray(ray_state.origin() + ray_state.direction() * cursor,
                                   ray_state.direction(), boundary.t - cursor);
            $if(segment.in_medium()) {
                scene.mediums().dispatch(segment.medium, [&](const Medium *medium) {
                    ret *= medium->Tr(segment.ray, swl, sampler);
                });
            };
            $if(!boundary.hit) { $break; };
            segment.medium = boundary.medium;
            cursor = boundary.t;
        };
    }
    return ret;
}

TriangleVar Geometry::get_triangle(const Uint &buffer_index, const Uint &index) const noexcept {
    return bindless_array().buffer_var<Triangle>(buffer_index).read(index);
}

array<Var<Vertex>, 3> Geometry::get_vertices(const Uint &buffer_index,
                                             const Var<Triangle> &tri) const noexcept {
    BindlessArrayBuffer<Vertex> buffer = bindless_array().buffer_var<Vertex>(buffer_index);
    return {buffer.read(tri.i),
            buffer.read(tri.j),
            buffer.read(tri.k)};
}

LightEvalContext Geometry::compute_light_eval_context(const Uint &inst_id,
                                                      const Uint &prim_id,
                                                      const Float2 &bary) const noexcept {
    TriangleHitVar hit;
    hit.inst_id = inst_id;
    hit.prim_id = prim_id;
    hit.bary = bary;
    Interaction it = compute_surface_interaction(hit, false);
    LightEvalContext ret(it);
    return ret;
}

}// namespace vision
