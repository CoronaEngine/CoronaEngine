"""Execute the adapter's production conversion and binding with CPU backend types."""

from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / "src/systems/optics/vision/vision_medium_adapter.cpp"
TEMP = ROOT / ".workspace/tmp/mesh-medium-boundaries/import-adapter-cpu"


def function(source, signature):
    if signature not in source:
        raise AssertionError(f"Production adapter is missing required entry point: {signature}")
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 0
    for index in range(opening, len(source)):
        depth += (source[index] == "{") - (source[index] == "}")
        if depth == 0:
            return source[start:index + 1]
    raise AssertionError("Unbalanced production adapter")


def json_include():
    include = ROOT / "third_party/nlohmann_json/single_include"
    if not (include / "nlohmann/json.hpp").is_file():
        raise AssertionError("third_party/nlohmann_json headers are required")
    return include


class VisionMediumAdapterTests(unittest.TestCase):
    def test_geometry_rebuild_retains_null_shapes_and_defers_incomplete_staging(self):
        source = (ROOT / "src/systems/optics/vision/vision_geometry_adapter.cpp").read_text(encoding="utf-8-sig")
        builder = function(source, "VisionBuildResult build_vision_geometry(")
        program = r'''
#include <nlohmann/json.hpp>
#include <iostream>
#include <stdexcept>
#include <vector>
namespace vision {
struct GeometryData { void retain_static_meshes(int) {} };
struct Geometry { GeometryData shared; auto* data() { return &shared; } };
struct Materials { void remove_unused_elements() {} };
struct Scene {
    Geometry geo;
    Materials materials;
    bool enabled{true};
    std::vector<int> instances, uploaded;
    unsigned fills{}, updates{};
    auto& geometry() { return geo; }
    auto& material_registry() { return materials; }
    void clear_shapes() { instances.clear(); }
    void fill_instances() { uploaded = instances; ++fills; }
    void update_geometry_instances() { ++updates; }
};
}
struct VisionBuildResult {
    int instance_count{}, skipped_no_data{};
    bool materials_only{};
    bool complete() const { return skipped_no_data == 0; }
};
bool source_ready = true;
using VisionMaterialBindings = int;
std::vector<int> stage_scene_geometry(VisionBuildResult& result, vision::Scene*, const VisionMaterialBindings*) {
    result.instance_count = 1;
    result.skipped_no_data = source_ready ? 0 : 1;
    return {1};
}
using Palettes = int;
int match_published_meshes(vision::Scene&, const std::vector<int>&, const VisionMaterialBindings*) { return 0; }
bool can_reuse_geometry(vision::Scene&, const std::vector<int>&, int) { return false; }
void append_prepared_group(vision::Scene& scene, int group, VisionBuildResult&, Palettes&) {
    scene.instances.push_back(group);
}
std::size_t append_vision_medium_shapes(vision::Scene& scene, const nlohmann::json* media) {
    if (!scene.enabled || !media) return 0;
    for (const auto& boundary : media->at("boundaries")) scene.instances.push_back(boundary.get<int>());
    return media->at("boundaries").size();
}
__BUILDER__
void require(bool good, const char* message) { if (!good) throw std::runtime_error(message); }
int main() {
    const nlohmann::json media = {{"boundaries", {2}}};
    vision::Scene scene;
    for (int rebuild = 0; rebuild < 2; ++rebuild) {
        const auto result = build_vision_geometry(scene, &media, nullptr);
        require(result.complete() && result.instance_count == 1,
                "surface readiness telemetry changed when adding a null boundary");
        require(scene.instances == std::vector<int>{1,2} && scene.uploaded == scene.instances,
                "topology rebuild lost, duplicated, or uploaded before adding the null shape");
        require(scene.fills == unsigned(rebuild + 1) && scene.updates == unsigned(rebuild + 1),
                "complete rebuild did not refresh ordinary geometry once");
    }
    source_ready = false;
    const auto incomplete = build_vision_geometry(scene, &media, nullptr);
    require(!incomplete.complete() && incomplete.instance_count == 0 &&
            scene.instances == std::vector<int>{1,2} && scene.uploaded == scene.instances &&
            scene.fills == 2 && scene.updates == 2,
            "incomplete staging mutated the accepted surface and null geometry");
    source_ready = true;
    vision::Scene disabled;
    disabled.enabled = false;
    build_vision_geometry(disabled, &media, nullptr);
    require(disabled.instances == std::vector<int>{1} && disabled.uploaded == disabled.instances,
            "disabled media added a null boundary during geometry build");
    vision::Scene no_media;
    build_vision_geometry(no_media, nullptr, nullptr);
    require(no_media.instances == std::vector<int>{1}, "missing media changed surface-only geometry");
    std::cout << "PASS topology rebuild retains null shapes and incomplete staging retains accepted geometry\n";
}
'''.replace("__BUILDER__", builder)
        compiler = shutil.which("g++")
        self.assertIsNotNone(compiler)
        TEMP.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="rebuild-", dir=TEMP) as directory:
            cpp, executable = Path(directory) / "rebuild.cpp", Path(directory) / "rebuild.exe"
            cpp.write_text(program, encoding="utf-8")
            built = subprocess.run([compiler, "-std=c++20", "-O0", "-I", str(json_include()),
                                    str(cpp), "-o", str(executable)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            run = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("PASS topology rebuild", run.stdout)

    def test_combines_resource_mesh_instances_and_authored_normals(self):
        program = r'''
#include "src/systems/optics/vision/vision_medium_mesh.h"
#include <iostream>
using namespace Corona::Systems::Vision;
// Replace only the resource I/O and GPU ownership at this unit boundary.
// SceneData, mesh combination, and the adapter loader below are production code.
namespace vision {
struct Vertex { std::array<float,3> pos,n; std::array<float,2> uv,uv2; };
struct Triangle { unsigned a,b,c; Triangle(unsigned x,unsigned y,unsigned z):a(x),b(y),c(z){} };
struct Mesh {
    std::vector<Vertex> vertices; std::vector<Triangle> triangles;
    Mesh(std::vector<Vertex> v, std::vector<Triangle> t):vertices(std::move(v)),triangles(std::move(t)){}
};
}
namespace Corona::Resource {
std::shared_ptr<Scene> fixture;
std::filesystem::path imported_path;
AssimpImportOptions imported_options;
IResource::IResource(const std::filesystem::path&) {}
Scene::Scene(const std::filesystem::path& p): IResource(p) {}
SceneParser::SceneParser() = default;
ResourceCache::~ResourceCache() = default;
std::shared_ptr<IResource> IParser::import_from(const std::filesystem::path& p, ResourceCache&) {
    imported_path = p; imported_options = static_cast<SceneParser*>(this)->assimp_options;
    return fixture;
}
}
namespace Resource = Corona::Resource;
__LOADER__
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class F> void rejects(F f) {
    bool rejected = false; try { f(); } catch (const std::exception&) { rejected = true; }
    require(rejected, "invalid geometry accepted");
}
int main() {
    Corona::Resource::SceneData source;
    Corona::Resource::MeshData part;
    part.vertices = {{{0,0,2},{0,0,-1}}, {{1,0,2},{0,0,-1}}, {{0,1,2},{0,0,-1}}};
    part.indices = {0,1,2}; // Authored normals oppose the source winding.
    source.meshes.push_back(part);
    Corona::Resource::MeshInstanceData first;
    first.mesh_index = 0;
    source.mesh_instances.push_back(first);
    auto reflected = first;
    reflected.transform[0] = -2;
    reflected.transform[5] = 3;
    reflected.transform[12] = 7;
    source.mesh_instances.push_back(reflected);
    auto mesh = combine_medium_mesh(source, false);
    require(mesh.vertices.size() == 6 && mesh.indices.size() == 6, "instances were dropped or separated");
    require(mesh.vertices[0].position[2] == 2 && mesh.vertices[4].position[0] == 5,
            "asset coordinates reflected or node transform lost");
    require(mesh.indices == std::vector<std::uint32_t>({0,2,1,3,4,5}),
            "authored normals or reflected node winding lost");
    auto flipped = combine_medium_mesh(source, true);
    require(flipped.indices == std::vector<std::uint32_t>({0,1,2,3,5,4}) &&
            flipped.vertices[0].normal[2] > 0, "flip_normals was not applied exactly once");
    source.mesh_instances.clear();
    require(combine_medium_mesh(source, false).indices.size() == 3, "uninstanced mesh lost");
    auto invalid = source;
    invalid.meshes[0].indices[0] = 30;
    rejects([&] { combine_medium_mesh(invalid, false); });
    invalid = source; invalid.meshes[0].indices.pop_back();
    rejects([&] { combine_medium_mesh(invalid, false); });
    invalid = source; invalid.meshes[0].vertices[0].position[0] = std::numeric_limits<float>::infinity();
    rejects([&] { combine_medium_mesh(invalid, false); });
    invalid = source; first.transform[0] = 0; invalid.mesh_instances.push_back(first);
    rejects([&] { combine_medium_mesh(invalid, false); });
    invalid = {}; rejects([&] { combine_medium_mesh(invalid, false); });
    Resource::fixture = std::make_shared<Resource::Scene>("fixture.obj");
    Resource::fixture->data = source;
    auto loaded = load_vision_medium_mesh("D:/fixtures/boundary.obj", false);
    const auto& options = Resource::imported_options;
    require(options.geometry_only && !options.normalize_model && !options.simplify_mesh &&
            !options.convert_left_handed && !options.flip_uvs && !options.flip_normals,
            "loader changed geometry basis, density geometry or orientation before combination");
    require(Resource::imported_path == std::filesystem::path("D:/fixtures/boundary.obj") &&
            loaded->vertices.size() == 3 && loaded->vertices[0].pos[2] == -2 &&
            loaded->vertices[0].n[2] == 1 && loaded->triangles[0].b == 1,
            "ordinary mesh basis or authored outward winding was lost");
    rejects([&] { load_vision_medium_mesh("relative.obj", false); });
    Resource::fixture.reset();
    rejects([&] { load_vision_medium_mesh("D:/fixtures/missing.ply", false); });
    std::cout << "PASS combined instances, authored normals, reflections, flip and validation\n";
}
'''.replace("__LOADER__", function(SOURCE.read_text(encoding="utf-8-sig"),
                                       "std::shared_ptr<::vision::Mesh> load_vision_medium_mesh("))
        compiler = shutil.which("g++")
        self.assertIsNotNone(compiler)
        TEMP.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="mesh-", dir=TEMP) as directory:
            cpp, executable = Path(directory) / "mesh.cpp", Path(directory) / "mesh.exe"
            cpp.write_text(program, encoding="utf-8")
            built = subprocess.run([compiler, "-std=c++20", "-O0", "-I", str(ROOT),
                                    "-I", str(ROOT / "include"), "-I", str(ROOT / "src"), str(cpp), "-o", str(executable)],
                                   capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            run = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("PASS combined instances", run.stdout)

    def test_production_adapter_preserves_density_transform_and_explicit_interfaces(self):
        self.assertTrue(SOURCE.is_file(), "Vision medium adapter is missing")
        source = SOURCE.read_text(encoding="utf-8-sig")
        helpers = "\n".join(function(source, signature) for signature in (
            "nlohmann::json vision_medium_descriptor_json(",
            "::vision::float4x4 vision_medium_boundary_transform(",
            "std::shared_ptr<::vision::Medium> resolve_vision_medium(",
            "unsigned vision_medium_id(",
            "void bind_vision_medium_interface(",
            "VisionMediaTelemetry configure_vision_media(",
            "std::size_t append_vision_medium_shapes(",
            "void attach_vision_medium_interface(",
        ))
        program = r'''
#include <nlohmann/json.hpp>
#include "src/systems/optics/vision/vision_medium_mesh.h"
using Corona::Systems::Vision::medium_mesh_transform_determinant;
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <unordered_map>
namespace vision {
constexpr unsigned InvalidUI32 = UINT32_MAX;
using DataWrap = nlohmann::json;
struct ParameterSet { nlohmann::json value; };
using float4x4 = std::array<std::array<float, 4>, 4>;
float4x4 make_float4x4(float diagonal) {
    float4x4 matrix{}; for (int i = 0; i < 4; ++i) matrix[i][i] = diagonal; return matrix;
}
struct MediumDesc {
    std::string name;
    nlohmann::json value;
    void init(ParameterSet parameter) { value = parameter.value; }
};
struct Medium {
    MediumDesc description;
    unsigned id;
    const auto& name() const { return description.name; }
    unsigned index() const { return id; }
};
struct MediumsDesc { std::vector<MediumDesc> mediums; bool process{}; std::string global; };
struct Mediums : std::vector<std::shared_ptr<Medium>> {
    unsigned encode_id(unsigned index, const Medium*) const { return 100 + index; }
};
struct GlobalMedium { std::string name; void reset() {} };
struct MediumRegistry {
    Mediums values;
    bool process{};
    GlobalMedium global;
    auto& elements() { return values; }
    auto& global_medium() { return global; }
    void set_process_mediums(bool enabled) { process = enabled; }
    bool process_mediums() const { return process && !values.empty(); }
};
struct Mesh {};
template<class T> using vector = std::vector<T>;
struct Box { void extend(const Box&) {} };
struct Material {};
struct ShapeInstance {
    std::shared_ptr<Mesh> mesh;
    unsigned material_id{InvalidUI32};
    float4x4 object_to_world{};
    std::string name;
    Box aabb;
    std::shared_ptr<Medium> inside, outside;
    std::string inside_name, outside_name;
    unsigned inside_id{InvalidUI32}, outside_id{InvalidUI32};
    bool medium_transition{};
    ShapeInstance() = default;
    explicit ShapeInstance(std::shared_ptr<Mesh> value):mesh(std::move(value)){}
    void set_o2w(float4x4 value) { object_to_world = value; }
    void set_name(const std::string& value) { name = value; }
    void set_material(std::shared_ptr<Material> value) { material_id = value ? 42u : InvalidUI32; }
    void update_material_id(unsigned value) { material_id = value; }
    void init_aabb() {}
    void set_inside(std::shared_ptr<Medium> value) { inside = std::move(value); }
    void set_outside(std::shared_ptr<Medium> value) { outside = std::move(value); }
    void set_inside_name(const std::string& value) { inside_name = value; }
    void set_outside_name(const std::string& value) { outside_name = value; }
    void update_inside_medium_id(unsigned id) { inside_id = id; medium_transition = true; }
    void update_outside_medium_id(unsigned id) { outside_id = id; medium_transition = true; }
};
struct ShapeGroup {
    Box aabb;
    std::vector<std::shared_ptr<ShapeInstance>> instances;
    void add_instance(const ShapeInstance& value) { instances.push_back(std::make_shared<ShapeInstance>(value)); }
};
struct GeometryData {
    std::vector<std::shared_ptr<Mesh>> meshes;
    auto register_mesh(std::shared_ptr<Mesh> mesh) { meshes.push_back(mesh); return mesh; }
};
struct MediumBoundary { float4x4 object_to_world; unsigned inside, outside; };
template<class T> using vector = std::vector<T>;
struct Geometry {
    GeometryData shared_data;
    std::vector<MediumBoundary> boundaries;
    void set_medium_boundaries(const std::vector<MediumBoundary>& source) { boundaries = source; }
    std::size_t boundary_count() const { return boundaries.size(); }
    bool process{};
    bool has_gpu_resource() const { return true; }
    void set_process_mediums(bool enabled) { process = enabled; }
    auto* data() { return &shared_data; }
};
struct Scene {
    MediumRegistry registry;
    Geometry geo;
    std::vector<std::shared_ptr<ShapeGroup>> groups;
    std::vector<std::shared_ptr<ShapeInstance>> ordinary_instances;
    auto& medium_registry() { return registry; }
    auto& mediums() { return registry.values; }
    auto& geometry() { return geo; }
    auto& instances() { return ordinary_instances; }
    bool process_mediums() const { return registry.process_mediums(); }
    void add_shape(std::shared_ptr<ShapeGroup> group) {
        // Existing Vision resolves an empty material name to an unnamed
        // material. The importer must explicitly retain null semantics.
        for (auto& instance : group->instances) instance->material_id = 42u;
        groups.push_back(group);
        ordinary_instances.insert(ordinary_instances.end(), group->instances.begin(), group->instances.end());
    }
    void load_mediums(const MediumsDesc& description) {
        for (const auto& medium : description.mediums)
            registry.values.push_back(std::make_shared<Medium>(Medium{medium, unsigned(registry.values.size())}));
    }
};
}
struct OpticsDevice { std::shared_ptr<const nlohmann::json> medium_interface; };
struct VisionMediaTelemetry { std::size_t medium_count{}, boundary_count{}; bool enabled{}; };
std::vector<std::pair<std::string, bool>> mesh_loads;
std::shared_ptr<vision::Mesh> load_vision_medium_mesh(const std::string& path, bool flip) {
    mesh_loads.emplace_back(path, flip);
    return std::make_shared<vision::Mesh>();
}
__HELPERS__
using nlohmann::json;
void require(bool good, const char* message) { if (!good) throw std::runtime_error(message); }
int main() {
    json media = {{"schema", 1}, {"mediums", {
        {{"id", "fog"}, {"type", "homogeneous"}, {"sigma_a", {0., .25, .5}},
         {"sigma_s", {1., 2., 3.}}, {"scale", .5}, {"g", -.2}},
        {{"id", "mist"}, {"type", "homogeneous"}, {"sigma_a", {0., 0., 0.}},
         {"sigma_s", {1., 1., 1.}}, {"scale", 2.}, {"g", 0.}}}},
        {"boundaries", {{{"id", "bounds"}, {"mesh", "D:/assets/bounds.obj"}, {"inside", "fog"}, {"outside", "mist"},
          {"object_to_world", {2., 0., 0., 5., 0., 3., 0., -2., 0., 0., 4., -7., 0., 0., 0., 1.}}}}}};
    const auto original = media;
    vision::Scene pt;
    auto counts = configure_vision_media(pt, &media, true);
    require(counts.medium_count == 2 && counts.boundary_count == 0 && counts.enabled &&
            pt.instances().empty() && mesh_loads.empty(), "configuration must load only medium definitions");
    auto surface = std::make_shared<vision::ShapeGroup>();
    surface->add_instance(vision::ShapeInstance{std::make_shared<vision::Mesh>()});
    pt.add_shape(surface);
    auto original_surface = pt.instances()[0];
    require(append_vision_medium_shapes(pt, &media) == 1 && pt.instances().size() == 2 &&
            pt.instances()[0] == original_surface && pt.groups.size() == 2,
            "null boundary did not append to the ordinary scene after existing surfaces");
    require(pt.registry.process && pt.geo.process, "registry/transport policy disagrees");
    auto description = pt.mediums()[0]->description;
    require(description.name == "fog" && description.value["type"] == "homogeneous", "medium identity lost");
    require(description.value["param"]["sigma_a"] == json({0., .25, .5}) &&
            description.value["param"]["sigma_s"] == json({1., 2., 3.}) &&
            description.value["param"]["scale"] == .5 && description.value["param"]["g"] == -.2,
            "coefficients pre-scaled, density scale omitted, or phase changed");
    require(mesh_loads == std::vector<std::pair<std::string, bool>>{{"D:/assets/bounds.obj", false}},
            "mesh path or default flip flag lost");
    const auto& boundary = *pt.instances()[1];
    require(boundary.inside_id == 100 && boundary.outside_id == 101 && boundary.medium_transition &&
            boundary.inside == pt.mediums()[0] && boundary.outside == pt.mediums()[1] &&
            boundary.inside_name == "fog" && boundary.outside_name == "mist",
            "ordinary boundary instance did not use existing encoded medium interfaces");
    require(boundary.material_id == vision::InvalidUI32 && pt.geo.data()->meshes.size() == 1 &&
            boundary.mesh == pt.geo.data()->meshes[0], "boundary material or mesh registry ownership is wrong");
    require(boundary.object_to_world[3][0] == 5 && boundary.object_to_world[3][1] == -2 &&
            boundary.object_to_world[3][2] == 7 && boundary.object_to_world[0][0] == 2 &&
            boundary.object_to_world[1][1] == 3 && boundary.object_to_world[2][2] == 4,
            "row-major source matrix transposed or Z-flipped incorrectly");
    auto rotated = media["boundaries"][0];
    rotated["object_to_world"] = {0., 0., 2., 5., 0., 3., 0., -2., 4., 0., 0., -7., 0., 0., 0., 1.};
    const auto reflected = vision_medium_boundary_transform(rotated);
    require(reflected[2][0] == -2 && reflected[0][2] == -4 && reflected[3][2] == 7,
            "instance transform failed to conjugate an off-axis mirrored source transform");
    // The source point (1,2,3) maps to (11,4,-3); Vision must see (11,4,3).
    const std::array<float,4> vertex = {1,2,-3,1};
    std::array<float,4> world{};
    for (unsigned row = 0; row < 4; ++row)
        for (unsigned column = 0; column < 4; ++column) world[row] += reflected[column][row] * vertex[column];
    require(world == std::array<float,4>{11,4,3,1}, "mesh and instance basis reflections did not compose");
    require(media == original, "raw source media mutated");
    auto shared = media;
    shared["boundaries"].push_back(shared["boundaries"][0]);
    shared["boundaries"][1]["id"] = "instance";
    shared["boundaries"].push_back(shared["boundaries"][0]);
    shared["boundaries"][2]["id"] = "flipped";
    shared["boundaries"][2]["flip_normals"] = true;
    vision::Scene instanced;
    configure_vision_media(instanced, &shared, true);
    require(append_vision_medium_shapes(instanced, &shared) == 3, "boundary count changed during import");
    require(mesh_loads.size() == 3 && mesh_loads.back().second &&
            instanced.instances()[0]->mesh == instanced.instances()[1]->mesh &&
            instanced.instances()[0]->mesh != instanced.instances()[2]->mesh &&
            instanced.instances()[0]->mesh != boundary.mesh && instanced.geo.data()->meshes.size() == 2,
            "mesh reuse crossed orientation or logical scene ownership");
    for (const auto index : {0, 12}) {
        auto invalid = media["boundaries"][0]; invalid["object_to_world"][index] = index == 0 ? 0 : 1;
        bool rejected = false;
        try { vision_medium_boundary_transform(invalid); } catch (const std::exception&) { rejected = true; }
        require(rejected, "singular or non-affine transform accepted");
    }
    OpticsDevice source;
    vision::ShapeInstance inherited;
    attach_vision_medium_interface(pt, inherited, source);
    require(!inherited.medium_transition && !inherited.inside && !inherited.outside,
            "undeclared glass interface changed the incident medium");
    source.medium_interface = std::make_shared<json>(json{{"inside", "mist"}, {"outside", "fog"}});
    vision::ShapeInstance glass;
    attach_vision_medium_interface(pt, glass, source);
    require(glass.medium_transition && glass.inside_id == 101 && glass.outside_id == 100 &&
            glass.inside == pt.mediums()[1] && glass.outside == pt.mediums()[0], "explicit glass interface lost");
    source.medium_interface = std::make_shared<json>(json{{"inside", nullptr}, {"outside", nullptr}});
    vision::ShapeInstance vacuum;
    attach_vision_medium_interface(pt, vacuum, source);
    require(vacuum.medium_transition && vacuum.inside_id == vision::InvalidUI32 &&
            vacuum.outside_id == vision::InvalidUI32, "explicit vacuum confused with inherited medium");
    auto rt = vision::Scene{};
    auto disabled = configure_vision_media(rt, &media, false);
    require(!disabled.enabled && disabled.medium_count == 0 && disabled.boundary_count == 0 &&
            rt.mediums().empty() && append_vision_medium_shapes(rt, &media) == 0 &&
            rt.instances().empty() && rt.groups.empty() && !rt.geo.process,
            "real-time scene acquired participating media");
    vision::ShapeInstance realtime_glass;
    attach_vision_medium_interface(rt, realtime_glass, source);
    require(!realtime_glass.medium_transition, "disabled scene bound an actor medium interface");
    require(pt.mediums().size() == 2 && pt.instances().size() == 2,
            "independent real-time configuration contaminated PT scene");
    auto no_boundaries = media;
    no_boundaries["boundaries"] = json::array();
    vision::Scene empty;
    configure_vision_media(empty, &no_boundaries, true);
    require(append_vision_medium_shapes(empty, &no_boundaries) == 0 && empty.groups.empty() &&
            append_vision_medium_shapes(empty, nullptr) == 0, "empty media created a spurious group");
    auto legacy = media;
    legacy["boundaries"][0].erase("mesh");
    legacy["boundaries"][0]["shape"] = "cube";
    vision::Scene old_mitsuba;
    auto legacy_counts = configure_vision_media(old_mitsuba, &legacy, true);
    require(legacy_counts.boundary_count == 1, "existing Mitsuba cube boundary was dropped");
    require(append_vision_medium_shapes(old_mitsuba, &legacy) == 0 && old_mitsuba.instances().empty(),
            "legacy cube incorrectly entered the PBRT mesh path");
    bool rejected = false;
    try { resolve_vision_medium(pt, "missing"); } catch (const std::exception&) { rejected = true; }
    require(rejected, "unknown medium reference silently became vacuum");
    std::cout << "PASS medium descriptors, single density scale, transformed boundary, encoded IDs, interfaces and isolation\n";
}
'''.replace("__HELPERS__", helpers)
        compiler = shutil.which("g++")
        self.assertIsNotNone(compiler, "A C++ compiler is required for adapter CPU tests")
        TEMP.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="import-adapter-", dir=TEMP) as directory:
            cpp, executable = Path(directory) / "adapter.cpp", Path(directory) / "adapter.exe"
            cpp.write_text(program, encoding="utf-8")
            result = subprocess.run([compiler, "-std=c++20", "-O1", "-I", str(json_include()), "-I", str(ROOT), "-I", str(ROOT / "include"), "-I", str(ROOT / "src"),
                                     str(cpp), "-o", str(executable)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("PASS medium descriptors", result.stdout)


if __name__ == "__main__":
    unittest.main()
