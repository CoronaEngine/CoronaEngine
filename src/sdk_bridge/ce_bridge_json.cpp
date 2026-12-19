#include "ce_bridge_json.h"

#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <utility>

namespace Corona::Host::EngineBridge {
namespace {

[[noreturn]] void bad(const char* message) { throw std::runtime_error(message); }

ce_vec3 vec3_from(const Json& value, const char* what) {
    if (!value.is_array() || value.size() != 3) bad(what);
    return ce_vec3{value[0].get<float>(), value[1].get<float>(), value[2].get<float>()};
}

ce_color4 color4_from(const Json& value, const char* what) {
    if (!value.is_array() || value.size() != 4) bad(what);
    return ce_color4{value[0].get<float>(), value[1].get<float>(), value[2].get<float>(),
                     value[3].get<float>()};
}

ce_euler_radians euler_from(const Json& value) {
    if (!value.is_object()) bad("rotation must be an object");
    ce_euler_radians result{};
    if (const auto it = value.find("pitch"); it != value.end()) result.pitch = it->get<float>();
    if (const auto it = value.find("yaw"); it != value.end()) result.yaw = it->get<float>();
    if (const auto it = value.find("roll"); it != value.end()) result.roll = it->get<float>();
    return result;
}

void fill_geometry(const Json& value, ce_geometry_desc& desc, StringPool& strings,
                   const ModelResolver& resolver) {
    ce_geometry_desc_default(&desc, sizeof desc);
    if (!value.is_object()) bad("geometry must be an object");
    if (const auto it = value.find("model"); it != value.end() && !it->is_null()) {
        if (!it->is_string()) bad("geometry.model must be a string");
        desc.model = strings.hold(it->get<std::string>());
    }
    if (const auto it = value.find("model_id"); it != value.end() && !it->is_null()) {
        const std::int64_t raw = it->get<std::int64_t>();
        if (raw < 0 || raw > 0xFFFFFFFFll) bad("geometry.model_id is out of range");
        if (raw != 0) {
            if (!resolver) bad("geometry.model_id requires a model resolver");
            desc.model_handle = resolver(static_cast<std::uint64_t>(raw));
        }
    }
    if (const auto it = value.find("import_flags"); it != value.end()) {
        desc.import_flags = it->get<std::uint32_t>();
    }
    if (const auto it = value.find("scale"); it != value.end()) {
        desc.scale = it->get<float>();
    }
}

void fill_texture(const Json& value, ce_material_texture& texture, StringPool& strings) {
    ce_material_texture_default(&texture);
    if (!value.is_object()) bad("material texture must be an object");
    if (const auto it = value.find("path"); it != value.end() && !it->is_null()) {
        if (!it->is_string()) bad("texture.path must be a string");
        texture.path = strings.hold(it->get<std::string>());
    }
    if (const auto it = value.find("encoding"); it != value.end() && !it->is_null()) {
        if (!it->is_string()) bad("texture.encoding must be a string");
        texture.encoding = strings.hold(it->get<std::string>());
    }
    if (const auto it = value.find("resource_id"); it != value.end() && !it->is_null()) {
        texture.has_resource_id = 1;
        texture.resource_id = it->get<std::uint64_t>();
    }
    if (const auto it = value.find("uv"); it != value.end() && !it->is_null()) {
        if (!it->is_array() || it->size() != 9) bad("texture uv must be a 9-element array");
        for (std::size_t index = 0; index < 9; ++index) {
            const float component = (*it)[index].get<float>();
            if (!std::isfinite(component)) bad("texture uv must contain finite numbers");
            texture.uv[index] = component;
        }
    }
    if (const auto it = value.find("wrap"); it != value.end() && !it->is_null()) {
        if (!it->is_string()) bad("texture.wrap must be a string");
        texture.wrap = strings.hold(it->get<std::string>());
    }
    if (const auto it = value.find("filter"); it != value.end() && !it->is_null()) {
        if (!it->is_string()) bad("texture.filter must be a string");
        texture.filter = strings.hold(it->get<std::string>());
    }
}

void fill_slot(const Json& value, ce_material_slot& slot, StringPool& strings) {
    ce_material_slot_default(&slot);
    if (!value.is_object()) bad("material slot must be an object");
    if (const auto it = value.find("constant"); it != value.end() && !it->is_null()) {
        slot.has_constant = 1;
        slot.constant = vec3_from(*it, "material slot constant must be [r,g,b]");
    }
    if (const auto it = value.find("texture"); it != value.end() && !it->is_null()) {
        slot.has_texture = 1;
        fill_texture(*it, slot.texture, strings);
    }
    if (const auto it = value.find("texture_sqrt"); it != value.end()) {
        slot.texture_sqrt = it->get<bool>() ? 1 : 0;
    }
}

void fill_principled(const Json& value, ce_principled_desc& desc, StringPool& strings) {
    ce_principled_desc_default(&desc);
    if (!value.is_object()) bad("appearance must be an object");
    if (const auto it = value.find("material"); it != value.end() && !it->is_null()) {
        if (!it->is_string()) bad("appearance.material must be a string");
        desc.material = strings.hold(it->get<std::string>());
    }
    if (const auto it = value.find("index"); it != value.end() && !it->is_null()) {
        desc.has_index = 1;
        desc.index = it->get<std::uint32_t>();
    }
    const auto fill_named_slot = [&](const char* key, ce_material_slot& slot) {
        const auto it = value.find(key);
        if (it != value.end() && !it->is_null()) fill_slot(*it, slot, strings);
    };
    fill_named_slot("base_color", desc.base_color);
    fill_named_slot("roughness", desc.roughness);
    fill_named_slot("metallic", desc.metallic);
    fill_named_slot("transmission", desc.transmission);
    fill_named_slot("coat", desc.coat);
    fill_named_slot("coat_roughness", desc.coat_roughness);
    if (const auto it = value.find("normal"); it != value.end() && !it->is_null()) {
        desc.has_normal = 1;
        fill_texture(*it, desc.normal, strings);
    }
    if (const auto it = value.find("emission"); it != value.end() && !it->is_null()) {
        desc.has_emission = 1;
        fill_slot(*it, desc.emission, strings);
    }
    if (const auto it = value.find("two_sided"); it != value.end()) {
        desc.two_sided = it->get<bool>() ? 1 : 0;
    }
}

}  // namespace

std::string asset_state_string(ce_asset_state state) {
    switch (state) {
        case CE_ASSET_QUEUED:
            return "queued";
        case CE_ASSET_LOADING:
            return "loading";
        case CE_ASSET_READY:
            return "ready";
        case CE_ASSET_FAILED:
            return "failed";
    }
    return "failed";
}

std::string body_to_string(ce_body_type body) {
    switch (body) {
        case CE_BODY_STATIC:
            return "static";
        case CE_BODY_DYNAMIC:
            return "dynamic";
        case CE_BODY_PHANTOM:
            return "phantom";
        case CE_BODY_KINEMATIC:
            return "kinematic";
    }
    return "dynamic";
}

ce_body_type body_from(const std::string& name) {
    if (name == "static") return CE_BODY_STATIC;
    if (name == "dynamic") return CE_BODY_DYNAMIC;
    if (name == "phantom") return CE_BODY_PHANTOM;
    if (name == "kinematic") return CE_BODY_KINEMATIC;
    throw std::runtime_error("body must be static, dynamic, kinematic or phantom");
}

Json to_json(const ce_vec3& value) { return Json::array({value.x, value.y, value.z}); }

Json to_json(const ce_color4& value) {
    return Json::array({value.r, value.g, value.b, value.a});
}

Json to_json(const ce_transform& value) {
    return Json{{"position", to_json(value.position)},
                {"rotation", Json{{"pitch", value.rotation.pitch},
                                  {"yaw", value.rotation.yaw},
                                  {"roll", value.rotation.roll}}},
                {"scale", to_json(value.scale)}};
}

Json to_json(const ce_aabb& value) {
    return Json{{"min", to_json(value.min)}, {"max", to_json(value.max)}};
}

Json to_json(const ce_pose& value) {
    return Json{{"position", to_json(value.position)},
                {"forward", to_json(value.forward)},
                {"world_up", to_json(value.world_up)},
                {"fov", value.fov}};
}

Json to_json(const ce_view& value) {
    return Json{{"open", value.open != 0}, {"width", value.width}, {"height", value.height}};
}

Json to_json(const ce_projection& value) {
    return Json{{"near_plane", value.near_plane},
                {"far_plane", value.far_plane},
                {"mirrored", value.mirrored != 0}};
}

Json to_json(const ce_asset_summary& value) {
    return Json{{"ready", value.ready}, {"loading", value.loading}, {"failed", value.failed}};
}

Json to_json(const ce_mechanics_desc& value) {
    return Json{{"body", body_to_string(value.body)},
                {"mass", value.mass},
                {"restitution", value.restitution},
                {"damping", value.damping},
                {"lock_linear", Json::array({value.lock_linear[0] != 0, value.lock_linear[1] != 0,
                                              value.lock_linear[2] != 0})},
                {"lock_angular", Json::array({value.lock_angular[0] != 0, value.lock_angular[1] != 0,
                                               value.lock_angular[2] != 0})}};
}

Json to_json(const ce_mechanics_state& value) {
    return Json{{"body", body_to_string(value.body)},
                {"mass", value.mass},
                {"restitution", value.restitution},
                {"damping", value.damping},
                {"lock_linear", Json::array({value.lock_linear[0] != 0, value.lock_linear[1] != 0,
                                              value.lock_linear[2] != 0})},
                {"lock_angular", Json::array({value.lock_angular[0] != 0, value.lock_angular[1] != 0,
                                               value.lock_angular[2] != 0})}};
}

Json to_json(const ce_environment_desc& value) {
    return Json{{"sun_direction", to_json(value.sun_direction)},
                {"sun_intensity", value.sun_intensity},
                {"sky_intensity", value.sky_intensity},
                {"gravity", to_json(value.gravity)},
                {"floor_y", value.floor_y},
                {"floor_restitution", value.floor_restitution},
                {"fixed_dt", value.fixed_dt}};
}

Json material_override_json(const ce_material_override& value, const std::string& name) {
    Json result{{"name", name}};
    if (value.has_index != 0) result["index"] = value.index;
    if (value.has_base_color != 0) result["base_color"] = to_json(value.base_color);
    if (value.has_emissive != 0) result["emissive"] = to_json(value.emissive);
    if (value.has_specular_color != 0) result["specular_color"] = to_json(value.specular_color);
    if (value.has_metallic != 0) result["metallic"] = value.metallic;
    if (value.has_roughness != 0) result["roughness"] = value.roughness;
    if (value.has_ior != 0) result["ior"] = value.ior;
    if (value.has_specular_factor != 0) result["specular_factor"] = value.specular_factor;
    if (value.has_normal_scale != 0) result["normal_scale"] = value.normal_scale;
    if (value.has_occlusion_strength != 0) result["occlusion_strength"] = value.occlusion_strength;
    if (value.has_clearcoat != 0) result["clearcoat"] = value.clearcoat;
    if (value.has_clearcoat_roughness != 0) {
        result["clearcoat_roughness"] = value.clearcoat_roughness;
    }
    if (value.has_transmission != 0) result["transmission"] = value.transmission;
    if (value.has_anisotropic != 0) result["anisotropic"] = value.anisotropic;
    if (value.has_unlit != 0) result["unlit"] = value.unlit != 0;
    if (value.has_double_sided != 0) result["double_sided"] = value.double_sided != 0;
    return result;
}

Json to_json(const ce_material_state& value) {
    return Json{{"base_color", to_json(value.base_color)},
                {"emissive", to_json(value.emissive)},
                {"specular_color", to_json(value.specular_color)},
                {"metallic", value.metallic},
                {"roughness", value.roughness},
                {"ior", value.ior},
                {"specular_factor", value.specular_factor},
                {"normal_scale", value.normal_scale},
                {"occlusion_strength", value.occlusion_strength},
                {"clearcoat", value.clearcoat},
                {"clearcoat_roughness", value.clearcoat_roughness},
                {"transmission", value.transmission},
                {"anisotropic", value.anisotropic},
                {"unlit", value.unlit != 0},
                {"double_sided", value.double_sided != 0}};
}

ce_transform transform_from(const Json& value) {
    ce_transform result{};
    result.scale = ce_vec3{1.0f, 1.0f, 1.0f};
    if (!value.is_object()) bad("transform must be an object");
    if (const auto it = value.find("position"); it != value.end() && !it->is_null()) {
        result.position = vec3_from(*it, "transform.position must be [x,y,z]");
    }
    if (const auto it = value.find("rotation"); it != value.end() && !it->is_null()) {
        result.rotation = euler_from(*it);
    }
    if (const auto it = value.find("scale"); it != value.end() && !it->is_null()) {
        result.scale = vec3_from(*it, "transform.scale must be [x,y,z]");
    }
    return result;
}

ce_pose pose_from(const Json& value) {
    ce_pose result{};
    result.forward = ce_vec3{0.0f, 0.0f, 1.0f};
    result.world_up = ce_vec3{0.0f, 1.0f, 0.0f};
    result.fov = 45.0f;
    if (!value.is_object()) bad("pose must be an object");
    if (const auto it = value.find("position"); it != value.end() && !it->is_null()) {
        result.position = vec3_from(*it, "pose.position must be [x,y,z]");
    }
    if (const auto it = value.find("forward"); it != value.end() && !it->is_null()) {
        result.forward = vec3_from(*it, "pose.forward must be [x,y,z]");
    }
    if (const auto it = value.find("world_up"); it != value.end() && !it->is_null()) {
        result.world_up = vec3_from(*it, "pose.world_up must be [x,y,z]");
    }
    if (const auto it = value.find("fov"); it != value.end()) result.fov = it->get<float>();
    return result;
}

ce_view view_from(const Json& value) {
    ce_view result{};
    result.width = 960;
    result.height = 540;
    if (!value.is_object()) bad("view must be an object");
    if (const auto it = value.find("open"); it != value.end()) result.open = it->get<bool>() ? 1 : 0;
    if (const auto it = value.find("width"); it != value.end()) result.width = it->get<std::int32_t>();
    if (const auto it = value.find("height"); it != value.end()) result.height = it->get<std::int32_t>();
    return result;
}

ce_projection projection_from(const Json& value) {
    ce_projection result{};
    result.near_plane = 0.1f;
    result.far_plane = 1000.0f;
    if (!value.is_object()) bad("projection must be an object");
    if (const auto it = value.find("near_plane"); it != value.end()) {
        result.near_plane = it->get<float>();
    }
    if (const auto it = value.find("far_plane"); it != value.end()) {
        result.far_plane = it->get<float>();
    }
    if (const auto it = value.find("mirrored"); it != value.end()) {
        result.mirrored = it->get<bool>() ? 1 : 0;
    }
    return result;
}

ce_mechanics_desc mechanics_from(const Json& value) {
    ce_mechanics_desc result{};
    ce_mechanics_desc_default(&result, sizeof result);
    if (!value.is_object()) bad("mechanics must be an object");
    if (const auto it = value.find("body"); it != value.end()) {
        result.body = static_cast<ce_body_type>(body_from(it->get<std::string>()));
    }
    if (const auto it = value.find("mass"); it != value.end()) result.mass = it->get<float>();
    if (const auto it = value.find("restitution"); it != value.end()) {
        result.restitution = it->get<float>();
    }
    if (const auto it = value.find("damping"); it != value.end()) result.damping = it->get<float>();
    const auto fill_lock = [&](const char* key, uint8_t (&target)[3]) {
        const auto it = value.find(key);
        if (it == value.end() || it->is_null()) return;
        if (!it->is_array()) bad("mechanics lock must be an array");
        for (std::size_t index = 0; index < 3 && index < it->size(); ++index) {
            target[index] = (*it)[index].get<bool>() ? 1 : 0;
        }
    };
    fill_lock("lock_linear", result.lock_linear);
    fill_lock("lock_angular", result.lock_angular);
    return result;
}

ce_mechanics_state mechanics_state_from(const Json& value) {
    ce_mechanics_state result{};
    ce_mechanics_state_default(&result);
    if (!value.is_object()) bad("mechanics state must be an object");
    if (const auto it = value.find("body"); it != value.end()) {
        result.body = static_cast<ce_body_type>(body_from(it->get<std::string>()));
    }
    if (const auto it = value.find("mass"); it != value.end()) result.mass = it->get<float>();
    if (const auto it = value.find("restitution"); it != value.end()) {
        result.restitution = it->get<float>();
    }
    if (const auto it = value.find("damping"); it != value.end()) result.damping = it->get<float>();
    const auto fill_lock = [&](const char* key, uint8_t (&target)[3]) {
        const auto it = value.find(key);
        if (it == value.end() || it->is_null()) return;
        if (!it->is_array()) bad("mechanics lock must be an array");
        for (std::size_t index = 0; index < 3 && index < it->size(); ++index) {
            target[index] = (*it)[index].get<bool>() ? 1 : 0;
        }
    };
    fill_lock("lock_linear", result.lock_linear);
    fill_lock("lock_angular", result.lock_angular);
    return result;
}

ce_move_input move_input_from(const Json& value) {
    ce_move_input result{};
    ce_move_input_default(&result);
    if (!value.is_object()) bad("move input must be an object");
    if (const auto it = value.find("velocity"); it != value.end() && !it->is_null()) {
        result.velocity = vec3_from(*it, "move.velocity must be [x,y,z]");
    }
    if (const auto it = value.find("dt"); it != value.end()) result.dt = it->get<float>();
    if (const auto it = value.find("jump"); it != value.end()) result.jump = it->get<bool>() ? 1 : 0;
    if (const auto it = value.find("turn"); it != value.end()) result.turn = it->get<bool>() ? 1 : 0;
    if (const auto it = value.find("facing"); it != value.end()) result.facing = it->get<float>();
    return result;
}

ce_environment_desc environment_from(const Json& value) {
    ce_environment_desc result{};
    ce_environment_desc_default(&result, sizeof result);
    if (!value.is_object()) bad("environment must be an object");
    if (const auto it = value.find("sun_direction"); it != value.end() && !it->is_null()) {
        result.sun_direction = vec3_from(*it, "environment.sun_direction must be [x,y,z]");
    }
    if (const auto it = value.find("sun_intensity"); it != value.end()) {
        result.sun_intensity = it->get<float>();
    }
    if (const auto it = value.find("sky_intensity"); it != value.end()) {
        result.sky_intensity = it->get<float>();
    }
    if (const auto it = value.find("gravity"); it != value.end() && !it->is_null()) {
        result.gravity = vec3_from(*it, "environment.gravity must be [x,y,z]");
    }
    if (const auto it = value.find("floor_y"); it != value.end()) result.floor_y = it->get<float>();
    if (const auto it = value.find("floor_restitution"); it != value.end()) {
        result.floor_restitution = it->get<float>();
    }
    if (const auto it = value.find("fixed_dt"); it != value.end()) {
        result.fixed_dt = it->get<float>();
    }
    return result;
}

ce_camera_desc camera_desc_from(const Json& value) {
    ce_camera_desc result{};
    ce_camera_desc_default(&result, sizeof result);
    if (!value.is_object()) bad("camera descriptor must be an object");
    if (const auto it = value.find("pose"); it != value.end() && !it->is_null()) {
        result.pose = pose_from(*it);
    }
    if (const auto it = value.find("view"); it != value.end() && !it->is_null()) {
        result.view = view_from(*it);
    }
    if (const auto it = value.find("projection"); it != value.end() && !it->is_null()) {
        result.projection = projection_from(*it);
    }
    return result;
}

GeometryDescJson geometry_from(const Json& value, const ModelResolver& resolver) {
    GeometryDescJson result;
    fill_geometry(value, result.value, result.strings, resolver);
    return result;
}

ce_material_override material_from(const Json& value, StringPool& strings) {
    ce_material_override result{};
    ce_material_override_default(&result);
    if (!value.is_object()) bad("material override must be an object");
    if (const auto it = value.find("name"); it != value.end() && !it->is_null()) {
        if (!it->is_string()) bad("material.name must be a string");
        result.name = strings.hold(it->get<std::string>());
    }
    if (const auto it = value.find("index"); it != value.end() && !it->is_null()) {
        result.has_index = 1;
        result.index = it->get<std::uint32_t>();
    }
    if (const auto it = value.find("base_color"); it != value.end() && !it->is_null()) {
        result.has_base_color = 1;
        result.base_color = color4_from(*it, "material.base_color must be [r,g,b,a]");
    }
    if (const auto it = value.find("emissive"); it != value.end() && !it->is_null()) {
        result.has_emissive = 1;
        result.emissive = vec3_from(*it, "material.emissive must be [r,g,b]");
    }
    if (const auto it = value.find("specular_color"); it != value.end() && !it->is_null()) {
        result.has_specular_color = 1;
        result.specular_color = vec3_from(*it, "material.specular_color must be [r,g,b]");
    }
    const auto fill_float = [&](const char* key, uint8_t& flag, float& target) {
        const auto it = value.find(key);
        if (it == value.end() || it->is_null()) return;
        flag = 1;
        target = it->get<float>();
    };
    fill_float("metallic", result.has_metallic, result.metallic);
    fill_float("roughness", result.has_roughness, result.roughness);
    fill_float("ior", result.has_ior, result.ior);
    fill_float("specular_factor", result.has_specular_factor, result.specular_factor);
    fill_float("normal_scale", result.has_normal_scale, result.normal_scale);
    fill_float("occlusion_strength", result.has_occlusion_strength, result.occlusion_strength);
    fill_float("clearcoat", result.has_clearcoat, result.clearcoat);
    fill_float("clearcoat_roughness", result.has_clearcoat_roughness, result.clearcoat_roughness);
    fill_float("transmission", result.has_transmission, result.transmission);
    fill_float("anisotropic", result.has_anisotropic, result.anisotropic);
    if (const auto it = value.find("unlit"); it != value.end() && !it->is_null()) {
        result.has_unlit = 1;
        result.unlit = it->get<bool>() ? 1 : 0;
    }
    if (const auto it = value.find("double_sided"); it != value.end() && !it->is_null()) {
        result.has_double_sided = 1;
        result.double_sided = it->get<bool>() ? 1 : 0;
    }
    return result;
}

std::vector<ce_material_override> materials_from(const Json& value, StringPool& strings) {
    if (!value.is_array()) bad("materials must be an array");
    std::vector<ce_material_override> result;
    result.reserve(value.size());
    for (const auto& entry : value) result.push_back(material_from(entry, strings));
    return result;
}

ActorDescJson actor_desc_from(const Json& value, const ModelResolver& resolver) {
    ActorDescJson result;
    ce_actor_desc_default(&result.value, sizeof result.value);
    if (!value.is_object()) bad("actor descriptor must be an object");
    if (const auto it = value.find("name"); it != value.end() && !it->is_null()) {
        result.value.name = result.strings.hold(it->get<std::string>());
    }
    if (const auto it = value.find("guid"); it != value.end() && !it->is_null()) {
        result.value.guid = result.strings.hold(it->get<std::string>());
    }
    if (const auto it = value.find("transform"); it != value.end() && !it->is_null()) {
        result.value.transform = transform_from(*it);
    }
    if (const auto it = value.find("visible"); it != value.end() && !it->is_null()) {
        result.value.visible = it->get<bool>() ? 1 : 0;
    }
    if (const auto it = value.find("geometry"); it != value.end() && !it->is_null()) {
        result.value.has_geometry = 1;
        fill_geometry(*it, result.value.geometry, result.strings, resolver);
    }
    if (const auto it = value.find("mechanics"); it != value.end() && !it->is_null()) {
        result.value.has_mechanics = 1;
        result.value.mechanics = mechanics_from(*it);
    }
    if (const auto it = value.find("materials"); it != value.end() && !it->is_null()) {
        result.materials = materials_from(*it, result.strings);
        result.value.materials = result.materials.empty() ? nullptr : result.materials.data();
        result.value.material_count = result.materials.size();
    }
    if (const auto it = value.find("appearance"); it != value.end() && !it->is_null()) {
        result.value.has_appearance = 1;
        fill_principled(*it, result.value.appearance, result.strings);
    }
    return result;
}

}  // namespace Corona::Host::EngineBridge
