#include "editor_reflection.h"

#include <reflection/javascript/reflection_binding.h>
#include <nlohmann/json.hpp>
#include <abi/reflection/api.h>
#include <sdk/operation_scope.h>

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
    policy.globals = {"engine.scenes", "engine.create_scene", "scene.get", "scene.revision"};
    policy.reflected_objects = {"Scene", "Actor", "Camera", "Model"};
    policy.resolve = resolve_selection;
    policy.validate_write = validate_write;
    auto binding = JavaScript::bind_reflection(*Reflection::api(ABI_VERSION), std::move(policy));
    return [binding = std::move(binding)](std::string_view op, const Data& params) {
        if (!params.contains("operationId")) return binding(op, params);
        const auto& id = params.at("operationId");
        require(id.is_string() && id.get_ref<const std::string&>().size() <= 128, "Invalid operation ID");
        Sdk::detail::OperationScope scope(id.get<std::string>());
        return binding(op, params);
    };
}
}  // namespace Corona::Host
