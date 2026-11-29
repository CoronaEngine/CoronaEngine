#include "vision_medium_adapter.h"

#include <corona/shared_data_hub.h>
#include <nlohmann/json.hpp>
#include <memory>
#include <stdexcept>
#include <unordered_map>

#include "base/import/project_desc.h"
#include "base/mgr/scene.h"
#include "base/shape.h"
#include "vision_medium_mesh.h"

namespace Corona::Systems::Vision {
namespace {

nlohmann::json vision_medium_descriptor_json(const nlohmann::json& source) {
    if (source.at("type") != "homogeneous") {
        throw std::invalid_argument("Unsupported Vision medium type");
    }
    // HomogeneousMedium applies scale when evaluating its coefficients. Keep
    // source sigma_a/sigma_s unscaled here so density is multiplied only once.
    return {{"type", "homogeneous"}, {"name", source.at("id")}, {"param", {
        {"sigma_a", source.at("sigma_a")}, {"sigma_s", source.at("sigma_s")},
        {"scale", source.at("scale")}, {"g", source.at("g")}}}};
}

::vision::float4x4 vision_medium_boundary_transform(const nlohmann::json& source) {
    const auto& values = source.at("object_to_world");
    if (!values.is_array() || values.size() != 16) {
        throw std::invalid_argument("Medium boundary requires 16 row-major transform values");
    }
    auto matrix = ::vision::make_float4x4(1.f);
    std::array<float, 16> validated;
    for (unsigned column = 0; column < 4; ++column) {
        for (unsigned row = 0; row < 4; ++row) {
            // Match the camera and surface world basis: Vision reflects Z.
            // Mesh vertices are already reflected, so instances use F * M * F.
            matrix[column][row] = values[row * 4 + column].get<float>() *
                (row == 2 ? -1.f : 1.f) * (column == 2 ? -1.f : 1.f);
            validated[column * 4 + row] = matrix[column][row];
        }
    }
    medium_mesh_transform_determinant(validated);
    return matrix;
}

std::shared_ptr<::vision::Mesh> load_vision_medium_mesh(const std::string& filename, bool flip_normals) {
    const auto path = std::filesystem::u8path(filename);
    if (filename.empty() || !path.is_absolute()) {
        throw std::invalid_argument("Medium boundary mesh path must be absolute");
    }
    Resource::SceneParser parser;
    parser.assimp_options.geometry_only = true;
    parser.assimp_options.normalize_model = false;
    parser.assimp_options.simplify_mesh = false;
    parser.assimp_options.convert_left_handed = false;
    parser.assimp_options.flip_uvs = false;
    Resource::ResourceCache cache;
    auto resource = std::dynamic_pointer_cast<Resource::Scene>(parser.import_from(path, cache));
    if (!resource) throw std::invalid_argument("Failed to load medium boundary mesh: " + filename);
    const auto combined = combine_medium_mesh(resource->data, flip_normals);
    std::vector<::vision::Vertex> vertices;
    vertices.reserve(combined.vertices.size());
    for (const auto& source : combined.vertices) {
        ::vision::Vertex vertex;
        vertex.pos = {source.position[0], source.position[1], -source.position[2]};
        vertex.n = {source.normal[0], source.normal[1], -source.normal[2]};
        vertex.uv = source.tex_coords;
        vertex.uv2 = {0.f, 0.f};
        vertices.push_back(vertex);
    }
    std::vector<::vision::Triangle> triangles;
    triangles.reserve(combined.indices.size() / 3);
    for (std::size_t i = 0; i < combined.indices.size(); i += 3) {
        triangles.emplace_back(combined.indices[i], combined.indices[i + 2], combined.indices[i + 1]);
    }
    return std::make_shared<::vision::Mesh>(std::move(vertices), std::move(triangles));
}

std::shared_ptr<::vision::Medium> resolve_vision_medium(::vision::Scene& scene,
    const nlohmann::json& reference) {
    if (reference.is_null()) return nullptr;
    const auto name = reference.get<std::string>();
    for (const auto& medium : scene.mediums()) {
        if (medium->name() == name) return medium;
    }
    throw std::invalid_argument("Unknown Vision medium reference: " + name);
}

unsigned vision_medium_id(::vision::Scene& scene, const std::shared_ptr<::vision::Medium>& medium) {
    return medium ? scene.mediums().encode_id(medium->index(), medium.get()) : ::vision::InvalidUI32;
}

void bind_vision_medium_interface(::vision::Scene& scene,
    ::vision::ShapeInstance& instance, const nlohmann::json& interface_data) {
    auto inside = resolve_vision_medium(scene, interface_data.at("inside"));
    auto outside = resolve_vision_medium(scene, interface_data.at("outside"));
    instance.set_inside(inside);
    instance.set_outside(outside);
    instance.set_inside_name(inside ? inside->name() : "");
    instance.set_outside_name(outside ? outside->name() : "");
    instance.update_inside_medium_id(vision_medium_id(scene, inside));
    instance.update_outside_medium_id(vision_medium_id(scene, outside));
}

}  // namespace

VisionMediaTelemetry configure_vision_media(::vision::Scene& scene,
    const nlohmann::json* media, bool enabled) {
    if (!scene.geometry().has_gpu_resource()) {
        throw std::logic_error("Medium configuration requires a private Geometry GPU resource");
    }
    auto& registry = scene.medium_registry();
    registry.elements().clear();
    registry.global_medium().reset();
    registry.global_medium().name.clear();
    registry.set_process_mediums(enabled);
    ::vision::MediumsDesc descriptions;
    descriptions.process = enabled;
    if (enabled && media) {
        if (media->at("schema") != 1) throw std::invalid_argument("Unsupported scene.media schema");
        for (const auto& source : media->at("mediums")) {
            ::vision::MediumDesc description;
            description.init(::vision::ParameterSet{
                ::vision::DataWrap::parse(vision_medium_descriptor_json(source).dump())});
            description.name = source.at("id").get<std::string>();
            descriptions.mediums.push_back(std::move(description));
        }
    }
    scene.load_mediums(descriptions);
    scene.geometry().set_process_mediums(scene.process_mediums());
    // Existing Mitsuba archives retain their original Vision cube path. New
    // mesh records are appended as ordinary shapes by the geometry builder.
    ::vision::vector<::vision::MediumBoundary> legacy_boundaries;
    if (enabled && media) {
        for (const auto& source : media->at("boundaries")) {
            if (source.contains("mesh")) continue;
            if (source.at("shape") != "cube") throw std::invalid_argument("Unsupported legacy medium boundary");
            legacy_boundaries.push_back({vision_medium_boundary_transform(source),
                vision_medium_id(scene, resolve_vision_medium(scene, source.at("inside"))),
                vision_medium_id(scene, resolve_vision_medium(scene, source.at("outside")))});
        }
    }
    scene.geometry().set_medium_boundaries(legacy_boundaries);
    return {scene.mediums().size(), scene.geometry().boundary_count(), scene.process_mediums()};
}

std::size_t append_vision_medium_shapes(::vision::Scene& scene, const nlohmann::json* media) {
    if (!scene.process_mediums() || !media || media->at("boundaries").empty()) return 0;
    auto group = std::make_shared<::vision::ShapeGroup>();
    std::size_t count = 0;
    std::unordered_map<std::string, std::shared_ptr<::vision::Mesh>> meshes;
    for (const auto& source : media->at("boundaries")) {
        if (!source.contains("mesh")) continue;
        const auto filename = source.at("mesh").get<std::string>();
        const bool flip_normals = source.value("flip_normals", false);
        const auto key = filename + (flip_normals ? "\nflipped" : "\noriginal");
        auto& mesh = meshes[key];
        if (!mesh) {
            mesh = scene.geometry().data()->register_mesh(load_vision_medium_mesh(filename, flip_normals));
        }
        auto instance = std::make_shared<::vision::ShapeInstance>(mesh);
        instance->set_o2w(vision_medium_boundary_transform(source));
        instance->set_name("corona-medium:" + source.at("id").get<std::string>());
        bind_vision_medium_interface(scene, *instance, source);
        instance->init_aabb();
        group->aabb.extend(instance->aabb);
        group->add_instance(*instance);
        ++count;
    }
    if (!count) return 0;
    const auto first_instance = scene.instances().size();
    scene.add_shape(group);
    // Existing Scene::add_shape may resolve an empty material name to an
    // unnamed material. Preserve the source's explicit null interface here.
    for (std::size_t i = first_instance; i < scene.instances().size(); ++i) {
        scene.instances()[i]->set_material(std::shared_ptr<::vision::Material>{});
        scene.instances()[i]->update_material_id(::vision::InvalidUI32);
    }
    return count;
}

void attach_vision_medium_interface(::vision::Scene& scene,
    ::vision::ShapeInstance& instance, const OpticsDevice& optics) {
    if (!scene.process_mediums() || !optics.medium_interface) return;
    bind_vision_medium_interface(scene, instance, *optics.medium_interface);
}

}  // namespace Corona::Systems::Vision
