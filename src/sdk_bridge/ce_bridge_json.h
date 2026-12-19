#pragma once

// JSON conversion for the engine C ABI host bridge. The bridge speaks only the C ABI types;
// this module owns the descriptor/result translation that used to live in sdk_json/sdk_schema.
#include <CoronaEngineC.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Corona::Host::EngineBridge {

using Json = nlohmann::json;

/// Keeps descriptor string pointers alive for the duration of one C ABI call.
class StringPool {
   public:
    const char* hold(const std::string& value) {
        auto text = std::make_shared<std::string>(value);
        const char* result = text->c_str();
        values_.push_back(std::move(text));
        return result;
    }

   private:
    std::vector<std::shared_ptr<std::string>> values_;
};

using ModelResolver = std::function<ce_model(std::uint64_t)>;

std::string asset_state_string(ce_asset_state state);
std::string body_to_string(ce_body_type body);
ce_body_type body_from(const std::string& name);

Json to_json(const ce_vec3& value);
Json to_json(const ce_color4& value);
Json to_json(const ce_transform& value);
Json to_json(const ce_aabb& value);
Json to_json(const ce_pose& value);
Json to_json(const ce_view& value);
Json to_json(const ce_projection& value);
Json to_json(const ce_asset_summary& value);
Json to_json(const ce_mechanics_desc& value);
Json to_json(const ce_mechanics_state& value);
Json to_json(const ce_environment_desc& value);
Json material_override_json(const ce_material_override& value, const std::string& name);
Json to_json(const ce_material_state& value);

ce_transform transform_from(const Json& value);
ce_pose pose_from(const Json& value);
ce_view view_from(const Json& value);
ce_projection projection_from(const Json& value);
ce_mechanics_desc mechanics_from(const Json& value);
ce_mechanics_state mechanics_state_from(const Json& value);
ce_move_input move_input_from(const Json& value);
ce_environment_desc environment_from(const Json& value);
ce_camera_desc camera_desc_from(const Json& value);

struct GeometryDescJson {
    StringPool strings;
    ce_geometry_desc value{};
};

GeometryDescJson geometry_from(const Json& value, const ModelResolver& resolver = {});

struct ActorDescJson {
    StringPool strings;
    std::vector<ce_material_override> materials;
    ce_actor_desc value{};
};

ActorDescJson actor_desc_from(const Json& value, const ModelResolver& resolver = {});

ce_material_override material_from(const Json& value, StringPool& strings);
std::vector<ce_material_override> materials_from(const Json& value, StringPool& strings);

}  // namespace Corona::Host::EngineBridge
