"""Execute the real materializer: partial and failed imports must stay unpublished."""
from pathlib import Path
import subprocess

from tests.toolchain import find_compiler
from tests.systems.ui.test_native_scene_media import function, json_include


def test_scene_import_publishes_once_after_all_actors():
    root = Path(__file__).resolve().parents[3]
    source = (root / 'src/systems/ui/cef/editor_scene_service.cpp').read_text(encoding='utf-8')
    materialize = function(source, 'NativeEditorScene& materialize_scene_snapshot_into_state(')
    output = root / '.workspace/tmp/scene-import-publication'
    output.mkdir(parents=True, exist_ok=True)
    cpp, exe = output / 'test.cpp', output / 'test.exe'
    cpp.write_text(r'''
#include <nlohmann/json.hpp>
#include <array>
#include <cassert>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
using Json = nlohmann::json;
#define CFW_LOG_CRITICAL(...)
using StructuralCreateFailed = std::runtime_error;
int imported{}, published{}, expected{};
namespace Corona::API {
struct Camera {};
struct EnvironmentProperties { std::array<float,3> gravity{}; float floor_y{},floor_restitution{},fixed_dt{}; };
struct Environment {
 bool is_valid() const { return true; }
 void set_properties(EnvironmentProperties) {}
 void set_vision_display(bool,float,float,float,float,float) {}
};
struct Scene {
 bool enabled{true};
 bool is_valid() const { return true; }
 void set_enabled(bool v) { enabled=v; if(v) { assert(imported==expected); ++published; } }
 void set_authored_media(std::shared_ptr<const Json>) {}
 void set_environment(Environment*) {}
 void set_simulation_enabled(bool) {}
 void add_camera(Camera*) {}
 void set_active_camera(Camera*) {}
};
}
struct NativeEditorCamera { std::string camera_id{"source-camera"}; std::unique_ptr<Corona::API::Camera> engine_camera{std::make_unique<Corona::API::Camera>()}; };
struct NativeEditorScene {
 std::string archive_session,route,name,core_version,script_path,terrain_type,terrain_path;
 bool read_only{},frame_when_ready{},sun_enabled{};
 std::filesystem::path project_root;
 Json authored_lighting,load_diagnostics;
 std::shared_ptr<const Json> authored_media;
 std::array<float,3> sun_direction{};
 std::unique_ptr<Corona::API::Scene> engine_scene;
 std::unique_ptr<Corona::API::Environment> environment;
 std::vector<NativeEditorCamera> cameras;
 std::size_t active_camera_index{};
};
struct NativeEditorState { std::unique_ptr<NativeEditorScene> scene; std::string project_path; };
void validate_archive_snapshot(const Json&) {}
auto path_from_utf8(const std::string& v) { return std::filesystem::path(v); }
auto path_to_utf8(const std::filesystem::path& v) { return v.string(); }
auto stem_utf8(const std::string& v) { return std::filesystem::path(v).stem().string(); }
auto snapshot_float3(const Json&,std::array<float,3> v) { return v; }
void apply_native_scene_environment(NativeEditorScene&) {}
auto materialize_camera_snapshot(NativeEditorScene&,const Json&,std::size_t) { return NativeEditorCamera{}; }
void materialize_actor_snapshot(NativeEditorScene& scene,const Json& actor,bool,Json&) {
 assert(!scene.engine_scene->enabled); // No renderer may see a partial actor set.
 if(actor.value("fail",false)) throw std::runtime_error("import failed");
 ++imported;
}
MATERIALIZE
int main() {
 NativeEditorState state;
 Json diagnostics=Json::array();
 Json snapshot={{"project_root","project"},{"scene",{{"cameras",Json::array()},
     {"actors",Json::array({Json::object(),Json::object(),Json::object()})}}}};
 expected=3;
 auto& scene=materialize_scene_snapshot_into_state(state,snapshot,false,diagnostics);
 assert(imported==3 && published==1 && scene.engine_scene->enabled);
 imported=published=0;
 snapshot["scene"]["actors"][1]["fail"]=true;
 try { materialize_scene_snapshot_into_state(state,snapshot,false,diagnostics); assert(false); }
 catch(const std::runtime_error&) {}
 assert(imported==1 && published==0 && !state.scene && state.project_path.empty());
}
'''.replace('MATERIALIZE', materialize), encoding='utf-8')
    compiler = find_compiler()
    assert compiler, 'A C++ compiler is required for scene publication validation'
    subprocess.run([compiler, '-std=c++20', '-I', str(json_include()), str(cpp), '-o', str(exe)],
                   check=True, capture_output=True, text=True)
    subprocess.run([str(exe)], check=True, capture_output=True, text=True)
