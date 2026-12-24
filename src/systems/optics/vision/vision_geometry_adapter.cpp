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
#include <span>
#include <string_view>
#include <vector>
#include <unordered_map>
#include <unordered_set>

#include "base/mgr/geometry.h"
#include "base/mgr/scene.h"
#include "base/shape.h"
#include "base/using.h"
#include "math/basic_types.h"
#include "vision_material_adapter.h"
#include "vision_medium_adapter.h"

namespace Corona::Systems::Vision {

namespace {

struct CpuMeshData {
    std::vector<Corona::Resource::Vertex> vertices;
    std::vector<uint32_t> indices;
};

[[nodiscard]] auto load_cpu_mesh_from_resource(const Resource::Scene& source,
                                               std::size_t mesh_index,
                                               CpuMeshData& out_mesh) -> bool {
    if (mesh_index >= source.data.meshes.size()) {
        return false;
    }

    const auto& indices = source.get_mesh_indices(static_cast<uint32_t>(mesh_index));
    if (indices.empty()) {
        return false;
    }

    // Deformable meshes start in bind pose. The first completed GPU pose
    // replaces only their vertex data before tracing.
    const auto& bind_vertices = source.get_mesh_vertices(static_cast<uint32_t>(mesh_index));
    if (bind_vertices.empty()) {
        return false;
    }
    out_mesh.vertices.assign(bind_vertices.begin(), bind_vertices.end());
    out_mesh.indices.assign(indices.begin(), indices.end());
    return true;
}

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
    std::vector<Resource::BoneWeights> weights;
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

[[nodiscard]] bool valid_mesh(const CpuMeshData& mesh) {
    if (mesh.vertices.empty() || mesh.indices.empty() || mesh.indices.size() % 3 != 0) {
        return false;
    }
    for (const auto index : mesh.indices) {
        if (index >= mesh.vertices.size()) return false;
    }
    for (const auto& vertex : mesh.vertices) {
        for (int axis = 0; axis < 3; ++axis) {
            if (!std::isfinite(vertex.position[axis])) return false;
        }
    }
    return true;
}

std::shared_ptr<::vision::Mesh> convert_mesh(const CpuMeshData& data, bool deformable) {
    std::vector<::vision::Vertex> vertices;
    vertices.reserve(data.vertices.size());
    for (const auto& vertex : data.vertices) {
        ::vision::Vertex converted;
        converted.pos = {vertex.position[0], vertex.position[1], -vertex.position[2]};
        converted.n = {vertex.normal[0], vertex.normal[1], -vertex.normal[2]};
        converted.uv = {vertex.tex_coords[0], vertex.tex_coords[1]};
        converted.uv2 = {0.f, 0.f};
        vertices.push_back(converted);
    }
    std::vector<::vision::Triangle> triangles;
    triangles.reserve(data.indices.size() / 3);
    for (std::size_t i = 0; i < data.indices.size(); i += 3) {
        triangles.emplace_back(data.indices[i], data.indices[i + 2], data.indices[i + 1]);
    }
    return std::make_shared<::vision::Mesh>(std::move(vertices), std::move(triangles), deformable);
}

void stage_actor_geometry(EntityId actor_handle,
                          PreparedGroup& group,
                          VisionBuildResult& result) {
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
        Resource::ReadHandle<Resource::Scene> source;
        if (geometry->model_resource_handle != 0) {
            auto resource = Corona::find_model_resource(geometry->model_resource_handle);
            if (resource && resource->model_id != 0) {
                model_id = resource->model_id;
                source = Resource::ResourceManager::get_instance().acquire_read<Resource::Scene>(resource->model_id);
            }
        }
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
                    mesh.weights = bind.bone_weights;
                    prepared.bone_count = skeleton->bone_count;
                }
                if (!source_mesh && !native_mesh) {
                    ++result.invalid_data;
                    unavailable_meshes.insert(mesh_index);
                    continue;
                }
                CpuMeshData data;
                const bool loaded = (source_mesh && load_cpu_mesh_from_resource(*source, mesh_index, data)) ||
                    (mesh.weights.empty() && native_mesh && load_cpu_mesh_from_buffers(*native_mesh, data));
                if (!loaded || !valid_mesh(data)) {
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
                mesh.mesh = convert_mesh(data, !mesh.weights.empty());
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

std::vector<PreparedGroup> stage_scene_geometry(VisionBuildResult& result) {
    std::vector<PreparedGroup> groups;
    auto scenes = Corona::all_scenes();
    for (auto scene_it = scenes.cbegin(); scene_it != scenes.cend(); ++scene_it) {
        const auto& scene = *scene_it;
        if (!scene.enabled) continue;
        PreparedGroup group;
        // Raster frustum culling must not remove offscreen shadows, reflections
        // or indirect-light geometry from the ray-tracing scene.
        for (const auto actor : scene.actor_handles) stage_actor_geometry(actor, group, result);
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

// Compare once per staged mesh before retiring any live bindings. A cached
// registry key alone cannot detect edits to the original vertices or indices.
auto match_static_meshes(::vision::Scene& scene, std::vector<PreparedGroup>& groups,
                         const VisionMaterialBindings* published) {
    std::unordered_set<const ::vision::Mesh*> keep;
    if (scene.process_mediums()) return keep;
    const auto same = [](const auto& a, const auto& b) {
        return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(a.front())) == 0;
    };
    auto& data = *scene.geometry().data();
    const auto& instances = scene.instances();
    for (auto& group : groups) {
        for (auto& prepared : group) {
            const VisionMaterialBinding* binding = nullptr;
            if (published) {
                auto it = published->find(prepared.optics_handle);
                if (it != published->end()) binding = &it->second;
            }
            for (std::size_t i = 0; i < prepared.instances.size(); ++i) {
                auto& draw = prepared.instances[i];
                auto& source = prepared.meshes.at(draw.mesh_index);
                auto& staged = source.mesh;
                if (staged->deformable()) continue;
                // A surface index is only a hint. Edits can reorder draws or replace
                // geometry in place without changing vertex or triangle counts.
                const ::vision::ShapeInstance* prior = nullptr;
                if (binding && i < binding->surfaces.size()) {
                    const auto index = binding->surfaces[i].instance;
                    if (index < instances.size()) prior = instances[index].get();
                }
                if (!keep.contains(staged.get())) {
                    const auto matches = [&](const auto& current) {
                        return current && !current->deformable() && !current->deformed_bounds() &&
                               same(current->vertices(), staged->vertices()) &&
                               same(current->triangles(), staged->triangles());
                    };
                    auto current = prior ? prior->mesh() : nullptr;
                    if (!matches(current)) {
                        current = data.get_mesh(staged->hash());
                        if (!matches(current)) continue;
                    }
                    keep.insert(current.get());
                    staged = std::move(current);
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
                if (!instance->visible() || !instance->has_material() || staged != instance->mesh()) return false;
                if (instance->material()->parameters().alpha_masked) draw.previous_mask = instance->material();
                if (!same_transform(*instance, draw)) return false;
            }
        }
    }
    return true;
}

void append_prepared_group(::vision::Scene& scene, PreparedGroup& prepared_group, VisionBuildResult& result,
                           Palettes& palettes) {
    auto group = std::make_shared<::vision::ShapeGroup>();
    unsigned instance_index=static_cast<unsigned>(scene.instances().size());
    for (auto& prepared : prepared_group) {
        std::unordered_map<std::size_t, std::shared_ptr<::vision::Mesh>> meshes;
        std::unordered_map<std::size_t, std::shared_ptr<::vision::Material>> materials;
        for (auto& [mesh_index, source] : prepared.meshes) {
            auto mesh = std::move(source.mesh);
            if (mesh->deformable()) {
                auto& palette = palettes[{prepared.geometry_handle, prepared.model_id}];
                if (!palette) {
                    palette = std::make_shared<::vision::SkinningPalette>();
                    palette->matrices.resize(prepared.bone_count);
                }
                std::vector<::vision::SkinningVertex> inputs(source.weights.size());
                for (size_t i = 0; i < inputs.size(); ++i) {
                    const auto& influence = source.weights[i];
                    const auto scaled = influence.scaled_weights();
                    const auto& p = mesh->vertices()[i].pos;
                    auto& input = inputs[i];
                    input.bind_position = {p[0], p[1], p[2], 1.f};
                    for (int j = 0; j < Resource::MAX_BONE_INFLUENCE; ++j) {
                        input.bone_ids[j] = static_cast<uint32_t>(influence.ids[j]);
                        input.bone_weights[j] = scaled[j];
                    }
                }
                mesh->set_skinning_data(std::move(inputs), palette);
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
            auto material = source.previous_material ? source.previous_material
                                                     : create_vision_material(prepared.optics, material_source);
            if (!material) material = scene.obtain_black_body();
            material=scene.material_registry().register_(std::move(material));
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
            attach_vision_emission(scene, *instance, prepared.optics, material_source, instance_index);
            if (instance->has_emission()) maskable = false;
            result.transforms.push_back({prepared.transform_handle, instance_index, source.local});
            if (source.previous_bounds) instance->aabb = *source.previous_bounds;
            else instance->init_aabb();
            group->aabb.extend(instance->aabb);
            group->add_instance(*instance);
            ++instance_index;
        }
        // Visibility belongs to the whole actor. A single emissive submesh
        // requires rebuilding the light sampler when the actor disappears.
        if (maskable) {
            auto& binding = result.material_bindings[prepared.optics_handle];
            binding.overrides = prepared.optics.material_overrides;
            binding.principled = prepared.optics.principled;
            for (auto i = first_binding; i < result.transforms.size(); ++i) {
                result.transforms[i].optics = prepared.optics_handle;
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
    auto groups = stage_scene_geometry(result);
    if (!result.complete()) {
        result.instance_count = 0; // Existing scene is retained; nothing was added.
        return result;
    }

    const auto retained = match_static_meshes(scene, groups, published);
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
