#include "vision_geometry_adapter.h"

#include <horizon/core/logging.h>
#include <resource/resource_manager.h>
#include <resource/types/scene.h>
#include <core/shared_data_hub.h>
#include <systems/geometry/model_node_geometry.h>
#include <systems/geometry/model_node_import.h>

#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <vector>
#include <unordered_map>
#include <unordered_set>

#include "base/mgr/geometry.h"
#include "base/mgr/scene.h"
#include "base/shape.h"
#include "base/using.h"
#include "core/util/switch_profile.h"
#include "math/basic_types.h"
#include "math/transform.h"
#include "vision_material_adapter.h"
#include "vision_medium_adapter.h"

namespace Corona::Systems::Vision {

namespace {

struct CpuMeshData {
    std::vector<Corona::Resource::Vertex> vertices;
    std::vector<uint32_t> indices;
};

[[nodiscard]] auto load_cpu_mesh_from_buffers(const MeshDevice& mesh_dev,
                                              CpuMeshData& out_mesh) -> bool {
    HardwareBuffer const* vertex_buffer = &mesh_dev.vertexBuffer;
    if (!(*vertex_buffer) || vertex_buffer->getElementCount() == 0) {
        vertex_buffer = &mesh_dev.vertexStorageBuffer;
    }
    if (!(*vertex_buffer) || vertex_buffer->getElementCount() == 0) {
        return false;
    }

    const uint64_t vertex_bytes = vertex_buffer->getElementCount() * vertex_buffer->getElementSize();
    constexpr uint64_t vertex_stride = sizeof(Corona::Resource::Vertex);
    if (vertex_bytes == 0 || vertex_bytes % vertex_stride != 0) {
        return false;
    }

    out_mesh.vertices.resize(static_cast<std::size_t>(vertex_bytes / vertex_stride));
    if (!vertex_buffer->copyToData(out_mesh.vertices)) {
        out_mesh.vertices.clear();
        return false;
    }

    HardwareBuffer const* index_buffer = &mesh_dev.indexBuffer;
    if (!(*index_buffer) || index_buffer->getElementCount() == 0) {
        index_buffer = &mesh_dev.indexStorageBuffer;
    }
    if (!(*index_buffer) || index_buffer->getElementCount() == 0) {
        out_mesh.vertices.clear();
        return false;
    }

    const uint64_t index_bytes = index_buffer->getElementCount() * index_buffer->getElementSize();
    const uint64_t element_size = index_buffer->getElementSize();
    if (index_bytes == 0 || (element_size != 2 && element_size != 4)) {
        out_mesh.vertices.clear();
        return false;
    }

    std::vector<uint8_t> index_data(index_bytes);
    if (!index_buffer->copyToData(index_data)) {
        out_mesh.vertices.clear();
        return false;
    }

    out_mesh.indices.clear();
    out_mesh.indices.reserve(static_cast<std::size_t>(index_bytes / element_size));
    if (element_size == 2) {
        const auto* indices16 = reinterpret_cast<const uint16_t*>(index_data.data());
        const auto count = index_bytes / element_size;
        for (uint64_t i = 0; i < count; ++i) {
            out_mesh.indices.push_back(indices16[i]);
        }
    } else {
        const auto* indices32 = reinterpret_cast<const uint32_t*>(index_data.data());
        const auto count = index_bytes / element_size;
        for (uint64_t i = 0; i < count; ++i) {
            out_mesh.indices.push_back(indices32[i]);
        }
    }

    return !out_mesh.vertices.empty() && !out_mesh.indices.empty();
}

// Geometry is staged independently of raster residency. Holding copied CPU data
// also lets an asynchronous import fail without clearing the last complete scene.
struct PreparedMesh {
    std::shared_ptr<std::vector<::vision::SkinningVertex>> skinning;
    std::optional<::vision::Box3f> bind_bounds;
    bool clone_bind_mesh{};
    std::shared_ptr<::vision::Mesh> mesh;
    std::shared_ptr<::vision::Material> previous_material;
    std::array<float, 4> color{1.f, 1.f, 1.f, 1.f};
    std::shared_ptr<const MeshMaterialDevice> material;
    uint32_t material_index{};
};

struct PreparedInstance {
    std::size_t mesh_index{};
    std::size_t draw_index{};
    ::vision::float4x4 local;
    ::vision::float4x4 o2w{::vision::make_float4x4(1.f)};
    std::shared_ptr<::vision::Material> previous_mask;
    std::optional<::vision::Box3f> previous_bounds;
    std::shared_ptr<::vision::IAreaLight> previous_emission;
};

struct PreparedGeometry {
    EntityId geometry_handle{}, transform_handle{}, optics_handle{};
    std::uint64_t model_id{};
    unsigned bone_count{};
    OpticsDevice optics;
    std::unordered_map<std::size_t, PreparedMesh> meshes;
    std::vector<PreparedInstance> instances;
};

using PreparedGroup = std::vector<PreparedGeometry>;

// A run of actors from one imported model needs just one locked snapshot.
// Drop the lock and all hints before looking up a different resource. Use
// group indices because appending an actor can relocate the staging vector.
struct ModelInput {
    std::uint64_t model{};
    std::optional<Resource::ReadHandle<Resource::Scene>> read;
    std::unordered_map<std::size_t, std::size_t> converted;

    const Resource::Scene* acquire(std::uint64_t id) {
        if (model != id) {
            read.reset();
            converted.clear();
            model = id;
            if (id) read.emplace(Resource::ResourceManager::get_instance().acquire_read<Resource::Scene>(id));
        }
        return read && *read ? &**read : nullptr;
    }
};

[[nodiscard]] ::vision::float4x4 matrix_to_vision(const ktm::fmat4x4& source) {
    ::vision::float4x4 result = ::vision::make_float4x4(1.f);
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            result[column][row] = source[column][row] *
                ((row == 2) != (column == 2) ? -1.f : 1.f);
        }
    }
    return result;
}

// Convert directly from a locked resource (16-bit indices) or a raster
// readback (32-bit indices). Only the converted vectors outlive the lock.
std::shared_ptr<::vision::Mesh> convert_mesh(const auto& data, bool deformable,
                                             const std::shared_ptr<::vision::Mesh>& previous = {}) {
    if (data.vertices.empty() || data.indices.empty() || data.indices.size() % 3 != 0) return {};
    const auto convert = [](const Resource::Vertex& vertex) {
        ::vision::Vertex result;
        result.pos = {vertex.position[0], vertex.position[1], -vertex.position[2]};
        result.n = {vertex.normal[0], vertex.normal[1], -vertex.normal[2]};
        result.uv = {vertex.tex_coords[0], vertex.tex_coords[1]};
        result.uv2 = {0.f, 0.f};
        return result;
    };
    // Validate the entire imported mesh, including the winding conversion,
    // before borrowing existing static storage. An unchanged handle alone
    // cannot detect in-place edits to the original asset.
    if (previous && !deformable && !previous->deformable() && !previous->deformed_bounds() &&
        previous->vertices().size() == data.vertices.size() &&
        previous->triangles().size() == data.indices.size() / 3) {
        const auto same = [&] {
            for (std::size_t i = 0; i < data.indices.size(); i += 3) {
                const auto& t = previous->triangles()[i / 3];
                if (t.i != data.indices[i] || t.j != data.indices[i + 2] || t.k != data.indices[i + 1]) return false;
            }
            for (std::size_t i = 0; i < data.vertices.size(); ++i) {
                const auto v = convert(data.vertices[i]);
                if (std::memcmp(&v, &previous->vertices()[i], sizeof(v)) != 0) return false;
            }
            return true;
        };
        if (same()) return previous;
    }
    std::vector<::vision::Vertex> vertices;
    vertices.reserve(data.vertices.size());
    for (const auto& vertex : data.vertices) {
        for (int axis = 0; axis < 3; ++axis) {
            if (!std::isfinite(vertex.position[axis])) return {};
        }
        vertices.push_back(convert(vertex));
    }
    std::vector<::vision::Triangle> triangles;
    triangles.reserve(data.indices.size() / 3);
    for (std::size_t i = 0; i < data.indices.size(); i += 3) {
        const auto a = data.indices[i], b = data.indices[i + 1], c = data.indices[i + 2];
        if (a >= vertices.size() || b >= vertices.size() || c >= vertices.size()) return {};
        triangles.emplace_back(a, c, b);
    }
    return std::make_shared<::vision::Mesh>(std::move(vertices), std::move(triangles), deformable);
}

void stage_actor_geometry(EntityId actor_handle,
                          PreparedGroup& group,
                          VisionBuildResult& result, ModelInput& input, ::vision::Scene* live,
                          const VisionMaterialBindings* published) {
    auto& hub = SharedDataHub::instance();
    auto actor = Corona::find_actor(actor_handle);
    const auto* actor_profiles = Corona::find_profiles(actor_handle);
    if (!actor) {
        ++result.skipped_no_data;
        return;
    }

    for (const auto profile_handle : actor_profiles->handles) {
        auto profile = Corona::find_profile(profile_handle);
        if (!profile) {
            ++result.skipped_no_data;
            continue;
        }
        if (profile->optics_handle == 0) continue;
        auto optics = Corona::find_optics(profile->optics_handle);
        if (!optics) {
            ++result.skipped_no_data;
            continue;
        }
        const auto* optics_visibility = Corona::Ecs::try_get<Corona::Ecs::Visibility>(profile->optics_handle);
        if (optics_visibility != nullptr && !optics_visibility->visible) continue;
        if (optics->geometry_handle == 0) continue;
        ++result.candidate_count;
        auto geometry = Corona::find_geometry(optics->geometry_handle);
        if (!geometry) {
            ++result.skipped_no_data;
            continue;
        }
        if (geometry->gpu_build_state == GeometryDevice::GpuBuildState::Failed) {
            ++result.invalid_data;
            continue;
        }

        std::uint64_t model_id{};
        if (geometry->model_resource_handle != 0) {
            auto resource = Corona::find_model_resource(geometry->model_resource_handle);
            if (resource) model_id = resource->model_id;
        }
        const auto* source = input.acquire(model_id);
        if (!source) {
            // Mechanics may be updating the native buffers on a separate thread.
            std::lock_guard lock(hub.skinned_output_mutex);
            if (geometry->is_skinned || geometry->mesh_handles.empty()) {
                ++result.skipped_no_data;
                continue;
            }
        }

        PreparedGeometry prepared;
        prepared.optics_handle = profile->optics_handle;
        prepared.geometry_handle = optics->geometry_handle;
        prepared.model_id = model_id;
        prepared.transform_handle = geometry->transform_handle;
        prepared.optics = *optics;
        const VisionMaterialBinding* binding = nullptr;
        if (live && published && !live->process_mediums() && live->geometry().data()->device().software_trace()) {
            const auto it = published->find(profile->optics_handle);
            if (it != published->end()) binding = &it->second;
        }
        auto object_to_world = ::vision::make_float4x4(1.f);
        if (geometry->transform_handle != 0) {
            auto transform = Corona::find_transform(geometry->transform_handle);
            if (!transform) {
                ++result.skipped_no_data;
                continue;
            }
            object_to_world = matrix_to_vision(transform->compute_matrix());
        }

        // Runtime instances include edited node transforms/visibility. Before the
        // raster upload exists, use the identical imported CPU instance table.
        const auto* current_instances = &geometry->mesh_instances;
        std::optional<GeometryDevice> imported_node_storage;
        if (current_instances->empty() && source && !geometry->model_node_overrides.empty()) {
            // Persisted node edits may arrive before the native GPU build. Apply
            // the same node-delta code to CPU instances rather than briefly
            // exposing unedited source geometry in Vision.
            auto& imported_nodes = imported_node_storage.emplace();
            imported_nodes.model_nodes = ModelNodes::from_scene(source->data);
            imported_nodes.model_node_overrides = geometry->model_node_overrides;
            imported_nodes.node_instance_prefix = source->data.node_instance_prefix;
            imported_nodes.has_node_instance_prefix = source->data.has_node_instance_prefix;
            for (const auto& instance : source->data.mesh_instances) {
                MeshInstanceDevice converted;
                converted.mesh_index = instance.mesh_index;
                converted.node_index = instance.node_index;
                converted.transform = ModelNodes::ktm_matrix(instance.transform);
                converted.original_transform = converted.transform;
                imported_nodes.mesh_instances.push_back(converted);
            }
            if (imported_nodes.mesh_instances.empty()) {
                for (std::uint32_t mesh_index = 0; mesh_index < source->data.meshes.size(); ++mesh_index) {
                    MeshInstanceDevice instance;
                    instance.mesh_index = mesh_index;
                    instance.node_delta_prefix = !source->data.meshes[mesh_index].bone_weights.empty() && source->data.skeleton
                        ? source->data.skeleton->global_inverse : source->data.node_instance_prefix;
                    for (std::uint32_t node_index = 0; node_index < source->data.nodes.size(); ++node_index) {
                        if (source->data.nodes[node_index].mesh_index == mesh_index) {
                            instance.node_index = node_index;
                            break;
                        }
                    }
                    imported_nodes.mesh_instances.push_back(instance);
                }
            }
            if (!ModelNodes::apply_overrides(imported_nodes)) {
                ++result.invalid_data;
                continue;
            }
            current_instances = &imported_nodes.mesh_instances;
        }
        const bool runtime_instances = !current_instances->empty();
        const bool source_instances = !runtime_instances && source && !source->data.mesh_instances.empty();
        const std::size_t draw_count = runtime_instances ? current_instances->size()
            : source_instances ? source->data.mesh_instances.size()
            : source ? source->data.meshes.size() : geometry->mesh_handles.size();
        if (draw_count == 0) {
            ++result.invalid_data;
            continue;
        }
        std::unordered_set<std::size_t> unavailable_meshes;
        for (std::size_t draw_index = 0; draw_index < draw_count; ++draw_index) {
            std::size_t mesh_index = draw_index;
            auto local = ::vision::make_float4x4(1.f);
            if (runtime_instances) {
                const auto& instance = (*current_instances)[draw_index];
                if (!instance.visible) continue;
                mesh_index = instance.mesh_index;
                local = matrix_to_vision(instance.transform);
            } else if (source_instances) {
                const auto& instance = source->data.mesh_instances[draw_index];
                mesh_index = instance.mesh_index;
                ktm::fmat4x4 source_matrix = ktm::fmat4x4::from_eye();
                for (int column = 0; column < 4; ++column)
                    for (int row = 0; row < 4; ++row)
                        source_matrix[column][row] = instance.transform[column * 4 + row];
                local = matrix_to_vision(source_matrix);
            }
            if (unavailable_meshes.contains(mesh_index)) continue;
            if (!prepared.meshes.contains(mesh_index)) {
                PreparedMesh mesh;
                const MeshDevice* native_mesh = mesh_index < geometry->mesh_handles.size()
                    ? &geometry->mesh_handles[mesh_index] : nullptr;
                const bool source_mesh = source && mesh_index < source->data.meshes.size();
                if (!source_mesh && source && source->is_skinned()) {
                    ++result.skipped_no_data;
                    unavailable_meshes.insert(mesh_index);
                    continue;
                }
                if (source_mesh && !source->data.meshes[mesh_index].bone_weights.empty()) {
                    const auto& bind = source->data.meshes[mesh_index];
                    const auto& skeleton = source->data.skeleton;
                    if (bind.vertices.empty() || bind.indices.empty()) {
                        ++result.skipped_no_data;
                        unavailable_meshes.insert(mesh_index);
                        continue;
                    }
                    // SkinKernel addresses a packed palette in 32-bit float indices.
                    constexpr auto max_bones = std::numeric_limits<uint32_t>::max() / 16u;
                    if (!skeleton || skeleton->bone_count <= 0 || static_cast<uint32_t>(skeleton->bone_count) > max_bones ||
                        bind.bone_weights.size() != bind.vertices.size()) {
                        ++result.invalid_data;
                        unavailable_meshes.insert(mesh_index);
                        continue;
                    }
                    prepared.bone_count = skeleton->bone_count;
                }
                if (!source_mesh && !native_mesh) {
                    ++result.invalid_data;
                    unavailable_meshes.insert(mesh_index);
                    continue;
                }
                bool loaded = false;
                if (source_mesh) {
                    const auto& bind = source->data.meshes[mesh_index];
                    loaded = !bind.vertices.empty() && !bind.indices.empty();
                    const auto prior = input.converted.find(mesh_index);
                    if (prior != input.converted.end()) {
                        auto& first = group[prior->second].meshes.at(mesh_index);
                        // Compare one immutable bind snapshot against all live
                        // actors first. Only new writers need a private copy.
                        mesh.mesh = first.mesh;
                        mesh.clone_bind_mesh = first.mesh->deformable();
                        mesh.skinning = first.skinning;
                        if (mesh.clone_bind_mesh && !first.bind_bounds)
                            first.bind_bounds = first.mesh->compute_aabb();
                        mesh.bind_bounds = first.bind_bounds;
                    } else if (loaded) {
                        std::shared_ptr<::vision::Mesh> previous;
                        if (binding && prepared.instances.size() < binding->surfaces.size()) {
                            const auto slot = binding->surfaces[prepared.instances.size()].instance;
                            if (slot < live->instances().size()) previous = live->instances()[slot]->mesh();
                        }
                        mesh.mesh = convert_mesh(bind, !bind.bone_weights.empty(), previous);
                        if (mesh.mesh) input.converted.emplace(mesh_index, group.size());
                    }
                    if (mesh.mesh && mesh.mesh->deformable() && !mesh.skinning) {
                        mesh.skinning = std::make_shared<std::vector<::vision::SkinningVertex>>(bind.bone_weights.size());
                        for (size_t i = 0; i < mesh.skinning->size(); ++i) {
                            const auto& influence = bind.bone_weights[i];
                            const auto scaled = influence.scaled_weights();
                            const auto& p = mesh.mesh->vertices()[i].pos;
                            auto& input = (*mesh.skinning)[i];
                            input.bind_position = {p[0], p[1], p[2], 1.f};
                            for (int j = 0; j < Resource::MAX_BONE_INFLUENCE; ++j) {
                                input.bone_ids[j] = static_cast<uint32_t>(influence.ids[j]);
                                input.bone_weights[j] = scaled[j];
                            }
                        }
                    }
                }
                if (!loaded && native_mesh) {
                    CpuMeshData data;
                    loaded = load_cpu_mesh_from_buffers(*native_mesh, data);
                    if (loaded) mesh.mesh = convert_mesh(data, false);
                }
                if (!mesh.mesh) {
                    // Existing CPU assets with malformed triangles are permanent
                    // failures; missing mapped raster data can become ready later.
                    if (source_mesh || loaded) ++result.invalid_data;
                    else ++result.skipped_no_data;
                    unavailable_meshes.insert(mesh_index);
                    CFW_LOG_WARNING("Vision geometry adapter: unavailable/invalid mesh "
                                    "(actor={}, geometry={}, mesh={}, cpu_source={})",
                                    actor_handle, optics->geometry_handle, mesh_index, source_mesh);
                    continue;
                }
                if (native_mesh) {
                    mesh.color = native_mesh->materialColor;
                    mesh.material=native_mesh->material;
                    mesh.material_index=native_mesh->materialIndex;
                } else if (source_mesh) {
                    const auto material_index = source->data.meshes[mesh_index].material_index;
                    if (material_index < source->data.materials.size()) {
                        mesh.color = source->data.materials[material_index].base_color;
                        auto material=std::make_shared<MeshMaterialDevice>();
                        material->source=source->data.materials[material_index];
                        mesh.material=std::move(material);
                        mesh.material_index=material_index;
                    }
                }
                prepared.meshes.emplace(mesh_index, std::move(mesh));
            }
            prepared.instances.push_back({mesh_index, draw_index, local, object_to_world * local});
            ++result.instance_count;
        }
        if (!prepared.instances.empty()) group.push_back(std::move(prepared));
    }
}

std::vector<PreparedGroup> stage_scene_geometry(VisionBuildResult& result, ::vision::Scene* live = nullptr,
                                                const VisionMaterialBindings* published = nullptr) {
    ocarina::switch_profile::Scope profile{"geometry.stage", "geometry"};
    std::vector<PreparedGroup> groups;
    auto scenes = Corona::all_scenes();
    for (auto scene_it = scenes.cbegin(); scene_it != scenes.cend(); ++scene_it) {
        const auto& scene = *scene_it;
        if (!scene.enabled) continue;
        PreparedGroup group;
        ModelInput input;
        // Raster frustum culling must not remove offscreen shadows, reflections
        // or indirect-light geometry from the ray-tracing scene.
        for (const auto actor : scene.actor_handles) stage_actor_geometry(actor, group, result, input, live, published);
        if (!group.empty()) groups.push_back(std::move(group));
    }
    return groups;
}

using Palettes = std::map<std::pair<EntityId, std::uint64_t>, std::shared_ptr<::vision::SkinningPalette>>;

bool same_transform(const ::vision::ShapeInstance& instance, const PreparedInstance& draw) {
    const auto transform = instance.o2w();
    for (int col = 0; col < 4; ++col) {
        if (ocarina::any(transform[col] != draw.o2w[col])) return false;
    }
    return true;
}

// Imported meshes are staged from fresh CPU data. Compare the actual
// parameters, including texture handles, before keeping a registered BSDF.
// An alias to the live native material is not an independent snapshot.
auto imported_inputs(const Resource::MaterialData& m) {
    return std::tie(m.base_color, m.metallic, m.roughness, m.transmission, m.anisotropic, m.ior, m.specular_factor,
                    m.specular_color, m.emissive, m.normal_scale, m.occlusion_strength, m.clearcoat,
                    m.clearcoat_roughness, m.unlit, m.double_sided, m.metallic_channel, m.roughness_channel,
                    m.alpha_mode, m.alpha_cutoff, m.albedo_texture, m.normal_texture, m.metallic_texture,
                    m.roughness_texture, m.opacity_texture, m.occlusion_texture, m.emissive_texture,
                    m.specular_texture, m.specular_color_texture, m.name);
}

// Native meshes without an imported material use the solid-color branch
// of create_vision_material. Compare these only within one staged group.
auto solid_inputs(const OpticsDevice& o, const PreparedMesh& m) {
    return std::tie(m.color, o.metallic, o.roughness, o.subsurface, o.specular, o.specularTint,
                    o.anisotropic, o.sheen, o.sheenTint, o.clearcoat, o.clearcoatGloss);
}

// Compare once per staged mesh before retiring any live bindings. A cached
// registry key alone cannot detect edits to the original vertices or indices.
auto match_published_meshes(::vision::Scene& scene, std::vector<PreparedGroup>& groups,
                            const VisionMaterialBindings* published) {
    ocarina::switch_profile::Scope profile{"geometry.match", "geometry"};
    std::unordered_set<const ::vision::Mesh*> keep;
    if (scene.process_mediums()) return keep;
    const auto same = [](const auto& a, const auto& b) {
        return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(a.front())) == 0;
    };
    auto& data = *scene.geometry().data();
    const auto& instances = scene.instances();
    std::size_t slot = 0;
    const bool software = published && data.device().software_trace();
    for (auto& group : groups) {
        for (auto& prepared : group) {
            const VisionMaterialBinding* binding = nullptr;
            if (published) {
                auto it = published->find(prepared.optics_handle);
                if (it != published->end()) binding = &it->second;
            }
            for (std::size_t i = 0; i < prepared.instances.size(); ++i, ++slot) {
                auto& draw = prepared.instances[i];
                auto& source = prepared.meshes.at(draw.mesh_index);
                auto& staged = source.mesh;
                // A surface index is only a hint. Edits can reorder draws or replace
                // geometry in place without changing vertex or triangle counts.
                const ::vision::ShapeInstance* prior = nullptr;
                bool unchanged_surface = false;
                if (binding && i < binding->surfaces.size()) {
                    const auto& surface = binding->surfaces[i];
                    const auto index = surface.instance;
                    if (index < instances.size()) prior = instances[index].get();
                    if (software && prior && surface.material && source.material &&
                        surface.material != source.material && surface.material_index == source.material_index &&
                        binding->principled == prepared.optics.principled &&
                        binding->overrides == prepared.optics.material_overrides &&
                        imported_inputs(surface.material->source) == imported_inputs(source.material->source)) {
                        source.previous_material = prior->material();
                        unchanged_surface = true;
                    }
                }
                if (staged->deformable()) {
                    // Preserve an actor's private vertex and index allocations
                    // across unrelated spawns. Never intern writable meshes by
                    // content, and consume an old binding at most once.
                    if (software && prior && !prior->has_emission() && !keep.contains(staged.get()) &&
                        prior->name() == "corona-node:" + std::to_string(prepared.geometry_handle) + ":" +
                                         std::to_string(draw.draw_index)) {
                        const auto current = prior->mesh();
                        if (current && current->deformable() && !keep.contains(current.get()) &&
                            same(current->vertices(), staged->vertices()) &&
                            same(current->triangles(), staged->triangles())) {
                            keep.insert(current.get());
                            staged = current;
                            source.clone_bind_mesh = false;
                        }
                    }
                    continue;
                }
                if (!keep.contains(staged.get())) {
                    const auto matches = [&](const auto& current) {
                        if (current == staged) return true;
                        return current && !current->deformable() && !current->deformed_bounds() &&
                               same(current->vertices(), staged->vertices()) &&
                               same(current->triangles(), staged->triangles());
                    };
                    // For an unbound group its prior slot is still a useful hint.
                    auto current = prior ? prior->mesh() : slot < instances.size() ? instances[slot]->mesh() : nullptr;
                    if (!matches(current)) {
                        current = data.get_mesh(staged->hash());
                        if (!matches(current)) continue;
                    }
                    keep.insert(current.get());
                    staged = std::move(current);
                }
                // An area light's sampling table depends on its instance
                // index, static mesh, transform and emission inputs.
                if (software && slot < instances.size()) {
                    const auto& old = instances[slot];
                    if (old->mesh() == staged && same_transform(*old, draw)) {
                        draw.previous_bounds = old->aabb;
                        if (unchanged_surface && prior == old.get() && old->has_emission())
                            draw.previous_emission = old->emission();
                    }
                }
                if (!prior || prior->mesh() != staged) continue;
                if (same_transform(*prior, draw)) draw.previous_bounds = prior->aabb;
                // An authored graph and its overrides are immutable. Override
                // selection also depends on the imported material name and index.
                const auto& optics = prepared.optics;
                const auto& surface = binding->surfaces[i];
                const auto material_name = [](const auto& material) -> std::string_view {
                    return material ? std::string_view{material->source.name} : std::string_view{};
                };
                if (optics.principled && optics.principled->expressions &&
                    binding->principled == optics.principled &&
                    binding->overrides == optics.material_overrides &&
                    surface.material_index == source.material_index &&
                    material_name(surface.material) == material_name(source.material))
                    source.previous_material = prior->material();
            }
        }
    }
    return keep;
}

bool can_reuse_geometry(::vision::Scene& scene, std::vector<PreparedGroup>& groups, int count) {
    const auto& instances = scene.instances();
    if (scene.process_mediums() || instances.empty() || instances.size() != static_cast<std::size_t>(count) ||
        scene.geometry().accel().mesh_num() != instances.size()) return false;
    std::size_t index = 0;
    for (auto& group : groups) {
        for (auto& prepared : group) {
            for (auto& draw : prepared.instances) {
                const auto& instance = instances[index++];
                const auto& staged = prepared.meshes.at(draw.mesh_index).mesh;
                if (staged->deformable() || !instance->visible() || !instance->has_material() ||
                    staged != instance->mesh()) return false;
                if (instance->material()->parameters().alpha_masked) draw.previous_mask = instance->material();
                if (!same_transform(*instance, draw)) return false;
            }
        }
    }
    return true;
}

void append_prepared_group(::vision::Scene& scene, PreparedGroup& prepared_group, VisionBuildResult& result,
                           Palettes& palettes) {
    ocarina::switch_profile::Scope profile{"geometry.append", "geometry"};
    auto group = std::make_shared<::vision::ShapeGroup>();
    unsigned instance_index=static_cast<unsigned>(scene.instances().size());
    const bool software = !scene.process_mediums() && scene.geometry().data()->device().software_trace();
    struct Surface {
        const PreparedMesh* mesh{};
        const OpticsDevice* optics{};
    };
    std::map<std::pair<std::uint64_t, std::uint32_t>, Surface> surfaces;
    for (auto& prepared : prepared_group) {
        std::unordered_map<std::size_t, std::shared_ptr<::vision::Mesh>> meshes;
        std::unordered_map<std::size_t, std::shared_ptr<::vision::Material>> materials;
        for (auto& [mesh_index, source] : prepared.meshes) {
            auto mesh = std::move(source.mesh);
            if (mesh->deformable()) {
                if (source.clone_bind_mesh)
                    mesh = std::make_shared<::vision::Mesh>(mesh->vertices(), mesh->triangles(), true);
                // Reuse only the allocation. A missing pose must restore the
                // new bind data even if the old skeleton had the same mesh.
                mesh->set_deformed_bounds({});
                auto& palette = palettes[{prepared.geometry_handle, prepared.model_id}];
                if (!palette) {
                    palette = std::make_shared<::vision::SkinningPalette>();
                    palette->matrices.resize(prepared.bone_count);
                }
                // Reuse the live vector's capacity when a batch shares the
                // same input. Bone indices and weights can change in place.
                if (source.skinning.use_count() == 1) {
                    mesh->set_skinning_data(std::move(*source.skinning), palette);
                } else {
                    mesh->skinning_vertices() = *source.skinning;
                    mesh->skinning_palette() = palette;
                }
                source.skinning.reset();
            }
            mesh = scene.geometry().data()->register_mesh(mesh);
            meshes.emplace(mesh_index, mesh);
            if (mesh->deformable()) {
                result.skinned_meshes.push_back({prepared.geometry_handle, prepared.model_id, mesh_index, mesh});
            }
            MeshDevice material_source;
            material_source.materialColor = source.color;
            material_source.material=source.material;
            material_source.materialIndex=source.material_index;
            // The model and slot are only hints. Instances can have
            // different native colors or opt into a different material.
            if (software && !prepared.optics.principled && !prepared.optics.material_overrides) {
                auto& prior = surfaces[{prepared.model_id, source.material_index}];
                if (!source.previous_material && prior.mesh) {
                    const auto& material = prior.mesh->material;
                    const bool same_import = source.material && material &&
                        imported_inputs(material->source) == imported_inputs(source.material->source);
                    const bool same_color = !source.material && !material &&
                        solid_inputs(*prior.optics, *prior.mesh) == solid_inputs(prepared.optics, source);
                    if (same_import || same_color) source.previous_material = prior.mesh->previous_material;
                }
                prior = {&source, &prepared.optics};
            }
            auto material = source.previous_material ? source.previous_material
                                                     : create_vision_material(prepared.optics, material_source);
            if (!material) material = scene.obtain_black_body();
            material=scene.material_registry().register_(std::move(material));
            source.previous_material = material;
            materials.emplace(mesh_index, std::move(material));
        }
        const auto first_binding = result.transforms.size();
        bool maskable = !prepared.optics.medium_interface;
        for (const auto& source : prepared.instances) {
            auto instance = std::make_shared<::vision::ShapeInstance>(meshes.at(source.mesh_index));
            instance->set_o2w(source.o2w);
            instance->set_name("corona-node:" + std::to_string(prepared.geometry_handle) + ":" + std::to_string(source.draw_index));
            const auto& material = materials.at(source.mesh_index);
            // The registry interns identical materials. Unchanged cutouts elsewhere
            // in the scene must not invalidate an edit to an opaque surface.
            if (result.materials_only && source.previous_mask !=
                    (material->parameters().alpha_masked ? material : nullptr)) result.materials_only = false;
            instance->set_material(material);
            if (scene.process_mediums()) attach_vision_medium_interface(scene, *instance, prepared.optics);
            MeshDevice material_source;
            const auto& mesh=prepared.meshes.at(source.mesh_index);
            material_source.material=mesh.material;
            material_source.materialIndex=mesh.material_index;
            if (source.previous_emission) {
                auto emission = source.previous_emission;
                instance->set_emission(emission);
            } else attach_vision_emission(scene, *instance, prepared.optics, material_source, instance_index);
            if (instance->has_emission()) maskable = false;
            result.transforms.push_back({prepared.transform_handle, instance_index, source.local});
            const auto& m = source.o2w;
            if (source.previous_bounds) {
                instance->aabb = *source.previous_bounds;
            } else if (mesh.bind_bounds && m[0][1] == 0.f && m[0][2] == 0.f &&
                       m[1][0] == 0.f && m[1][2] == 0.f && m[2][0] == 0.f && m[2][1] == 0.f) {
                // A translation and a signed axis scale preserve exact
                // indexed bounds. Rotated actors still need a tight scan.
                instance->aabb = ocarina::transform_box(m, *mesh.bind_bounds);
            } else {
                instance->init_aabb();
            }
            group->aabb.extend(instance->aabb);
            group->add_instance(*instance);
            ++instance_index;
        }
        // Visibility belongs to the whole actor. A single emissive submesh
        // requires rebuilding the light sampler when the actor disappears.
        // Cache imported inputs for static emitters too, without enabling
        // the visibility-mask shortcut on a light-bearing actor.
        if (maskable || (software && !prepared.optics.medium_interface)) {
            auto& binding = result.material_bindings[prepared.optics_handle];
            binding.overrides = prepared.optics.material_overrides;
            binding.principled = prepared.optics.principled;
            for (auto i = first_binding; i < result.transforms.size(); ++i) {
                if (maskable) result.transforms[i].optics = prepared.optics_handle;
                const auto& mesh = prepared.meshes.at(prepared.instances[i - first_binding].mesh_index);
                binding.surfaces.push_back({result.transforms[i].instance_index, mesh.color,
                                            mesh.material, mesh.material_index});
            }
        }
    }
    scene.add_shape(group);
}

}  // namespace

bool try_update_vision_materials(::vision::Scene& scene, VisionMaterialBindings& bindings) {
    auto& materials = scene.materials();
    if (scene.process_mediums() || materials.mode() != ocarina::ETopology) return false;

    // Only numeric overrides can reuse the encoded parameters. In particular
    // an emission edit must also update the area light and sampling tables.
    const auto numeric = [](const auto& rows) {
        return !rows || std::all_of(rows->begin(), rows->end(), [](const auto& row) {
            return !row.emissive && !row.specular_color && !row.ior && !row.specular_factor &&
                   !row.transmission && !row.anisotropic && !row.normal_scale && !row.occlusion_strength &&
                   !row.clearcoat && !row.clearcoat_roughness && !row.unlit && !row.double_sided;
        });
    };
    std::vector<std::pair<VisionMaterialBinding*, std::shared_ptr<const Materials::Overrides>>> edits;
    std::unordered_map<unsigned, std::shared_ptr<::vision::Material>> replacements;
    std::unordered_set<uint64_t> new_hashes;
    std::unordered_set<unsigned> changed_instances;
    for (auto& [handle, binding] : bindings) {
        const auto* optics = Corona::find_optics(handle);
        if (!optics) return false;
        if (binding.overrides == optics->material_overrides) continue;
        if (!numeric(binding.overrides) || !numeric(optics->material_overrides)) return false;
        edits.emplace_back(&binding, optics->material_overrides);
        for (const auto& surface : binding.surfaces) {
            const auto& instance = scene.instances().at(surface.instance);
            const auto& old = instance->material();
            if (!old || old->parameters().alpha_masked || instance->has_emission()) return false;
            MeshDevice source;
            source.materialColor = surface.color;
            source.material = surface.material;
            source.materialIndex = surface.material_index;
            auto next = create_vision_material(*optics, source);
            if (!next || next->topology_hash() != old->topology_hash() ||
                next->parameters().hash() != old->parameters().hash() ||
                next->aligned_size() != old->aligned_size()) return false;
            if (next->hash() == old->hash()) continue;
            // ReSTIR can bake (1 - roughness) into separate gloss metadata.
            // A legacy specular tint may implicitly select that workflow.
            if (old->input_slot("roughness")->hash() != next->input_slot("roughness")->hash()) {
                const auto& workflow = old->parameters().workflow;
                if (workflow.empty()) {
                    const auto* tint = old->input_slot("spec_tint");
                    if (!tint || !tint->valid() || tint->node()->impl_type() != "number") return false;
                    const auto values = tint->average();
                    if (!std::all_of(values.begin(), values.end(), [](float v) { return v == 1.f; })) return false;
                } else if (workflow != "metallic_roughness") {
                    return false;
                }
            }
            // A change of lobe set, a shared material split or a merge requires
            // rebuilding the registry and instance IDs together.
            if (materials.get_datas(old.get()).empty() || scene.material_registry().get_element(next->hash()))
                return false;
            const auto [it, inserted] = replacements.try_emplace(old->index(), next);
            if (inserted && !new_hashes.insert(next->hash()).second) return false;
            if (!inserted && it->second->hash() != next->hash()) return false;
            changed_instances.insert(surface.instance);
        }
    }
    if (edits.empty()) return false;
    const auto& instances = scene.instances();
    for (unsigned i = 0; i < instances.size(); ++i) {
        if (!changed_instances.contains(i) && instances[i]->has_material() &&
            replacements.contains(instances[i]->material()->index())) return false;
    }

    // All checks precede publication. Preserve the registry index, topology
    // order and GPU allocation captured by the existing shaders.
    std::unordered_set<uint64_t> uploaded;
    for (auto& [index, next] : replacements) {
        next->set_index(index);
        (void)next->cal_offset(materials.data_index(materials[index].get()) * next->aligned_size());
        materials.replace(index, next);
        next->encode(materials.get_datas(next.get()));
    }
    for (auto i : changed_instances) {
        auto& instance = instances[i];
        instance->set_material(replacements.at(instance->material()->index()));
    }
    for (const auto& [index, next] : replacements) {
        if (uploaded.insert(next->topology_hash()).second)
            materials.get_datas(next.get()).upload_immediately();
    }
    for (auto& [binding, overrides] : edits) binding->overrides = std::move(overrides);
    return true;
}

ocarina::float4x4 skinning_matrix_to_vision(const std::array<float, 16>& matrix) {
    return matrix_to_vision(ModelNodes::ktm_matrix(matrix));
}

bool apply_vision_instance_transforms(::vision::Scene& scene, const std::vector<VisionInstanceTransform>& bindings,
                                      bool& visibility_changed) {
    bool changed = false;
    for (const auto& binding : bindings) {
        auto& instance = *scene.instances().at(binding.instance_index);
        if (binding.optics) {
            const auto* visibility = Corona::find_visibility(binding.optics);
            if (visibility && visibility->visible != instance.visible()) {
                instance.set_visible(visibility->visible);
                visibility_changed = true;
            }
        }
        if (!binding.transform) continue;
        const auto* transform = Corona::find_transform(binding.transform);
        if (!transform) continue;
        const auto o2w = matrix_to_vision(transform->compute_matrix()) * binding.local;
        const auto old = instance.o2w();
        for (int col = 0; col < 4; ++col) {
            if (ocarina::any(old[col] != o2w[col])) {
                instance.set_o2w(o2w);
                instance.init_aabb();
                changed = true;
                break;
            }
        }
    }
    return changed;
}

VisionBuildResult inspect_vision_geometry() {
    VisionBuildResult result;
    (void)stage_scene_geometry(result);
    return result;
}

VisionBuildResult build_vision_geometry(::vision::Scene& scene, const nlohmann::json* media,
                                        const VisionMaterialBindings* published) {
    VisionBuildResult result;
    auto groups = stage_scene_geometry(result, &scene, published);
    if (!result.complete()) {
        result.instance_count = 0; // Existing scene is retained; nothing was added.
        return result;
    }

    const auto retained = match_published_meshes(scene, groups, published);
    result.materials_only = can_reuse_geometry(scene, groups, result.instance_count);
    scene.clear_shapes();
    if (!result.materials_only) scene.geometry().data()->retain_static_meshes(retained);
    Palettes palettes;
    for (auto& group : groups) append_prepared_group(scene, group, result, palettes);
    append_vision_medium_shapes(scene, media);
    scene.material_registry().remove_unused_elements();
    scene.fill_instances();
    scene.update_geometry_instances();
    return result;
}



}  // namespace Corona::Systems::Vision
