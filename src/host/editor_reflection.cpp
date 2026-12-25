#include "editor_reflection.h"

#include <host/javascript/reflection_binding.h>
#include <nlohmann/json.hpp>
#include <services/reflection/api.h>

#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace Corona::Host {
namespace {
using Data = ScriptValue;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

std::vector<JavaScript::Lookup> resolve_selection(const Data& selection) {
    auto id = [&](const char* name) {
        const auto& value = selection.at(name);
        require(value.is_number() && value > 0 && value <= UINT32_MAX &&
                    value.get<double>() == value.get<uint32_t>(), "Invalid selection ID");
        return value.get<uint32_t>();
    };
    std::vector<JavaScript::Lookup> path{{"scene.get", id("scene")}};
    if (selection.contains("actor")) path.push_back({"actor_by_id", id("actor")});
    else if (selection.contains("camera")) path.push_back({"camera_by_id", id("camera")});
    else if (selection.contains("model")) path.push_back({"model", id("model")});
    require(selection.size() == path.size(), "Invalid scene selection");
    return path;
}

void validate_write(std::string_view type, std::string_view property,
                    const Data& patch, const JavaScript::ReadProperty& read) {
    if (type != "Scene" || property != "environment") return;
    require(read("has_authored_lighting") == false, "The imported scene supplies its own lighting");
    require(patch.is_object() && !patch.empty(), "Expected sun or sky parameters");
    auto number = [](const Data& value) {
        require(value.is_number() && std::abs(value.get<double>()) <= std::numeric_limits<float>::max(),
                "Expected a finite float");
        return value.get<double>();
    };
    for (const auto& [key, value] : patch.items()) {
        if (key == "sun_direction") {
            require(value.is_array() && value.size() == 3 &&
                    std::hypot(number(value[0]), number(value[1]), number(value[2])) >= 1e-5,
                    "Expected a nonzero sun direction");
        } else {
            require((key == "sun_intensity" || key == "sky_intensity") && number(value) >= 0,
                    "Expected a non-negative sun or sky intensity");
        }
    }
}
}  // namespace

ScriptBinding editor_reflection() {
    // Grant capabilities here. Signatures, defaults and mutability come from the SDK.
    JavaScript::Policy policy;
    policy.globals = {"engine.scenes", "engine.create_scene", "scene.get", "scene.revision",
                        "scene.stop_sound", "scene.sound_count", "actor.set_foot_plant", "actor.clear_foot_plant"};
    policy.objects = {
        {"Scene", {{"id", "name", "enabled", "simulation_enabled", "actor_count", "actors",
                   "cameras", "active_camera", "camera_count", "models", "environment", "has_authored_lighting"},
                   {"create_actor", "actor_by_id", "actor_by_guid", "play_sound", "destroy",
                   "camera_by_id", "create_camera", "model", "import_model", "request_screenshot", "screenshot_state"}}},
        {"Actor", {{"id", "guid", "name", "visible", "transform", "position", "rotation",
                    "asset_state", "has_body", "mechanics", "move_state", "materials", "animation", "bounds"},
                   {"move", "destroy", "play_animation", "pause_animation", "stop_animation",
                    "set_animation_speed", "set_animation_loop"}}},
        {"Camera", {{"id", "active", "pose", "view", "projection", "vision"}, {"activate", "destroy"}}},
        {"Model", {{"id", "state"}, {"release"}}}
    };
    policy.factories = {
        {"CameraDesc", "camera_desc"}, {"ActorDesc", "actor_desc"}, {"SoundDesc", "sound_desc"}, {"MoveInput", "move_input"},
        {"GeometryDesc", "geometry_desc"}, {"MechanicsDesc", "mechanics_desc"},
        {"Material", "material"}, {"PrincipledDesc", "principled_desc"},
        {"MaterialSlot", "material_slot"}, {"MaterialTexture", "material_texture"},
        {"Vec3", "vec3"}, {"Color", "color"}, {"Rotation", "rotation"}, {"Transform", "transform"}
    };
    policy.tuples = {"Vec3", "Color"};
    policy.resolve = resolve_selection;
    policy.validate_write = validate_write;
    return JavaScript::bind_reflection(*Reflection::api(ABI_VERSION), std::move(policy));
}
}  // namespace Corona::Host
