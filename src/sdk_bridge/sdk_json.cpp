#include "sdk_json.h"

#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace Corona::Sdk::Bridge {
namespace {

using Systems::UI::DynamicValue;
using Systems::UI::JsonText;

template <class T>
const T& expect(const DynamicValue& value) {
    if (const auto* typed = std::get_if<T>(&value)) {
        return *typed;
    }
    throw std::runtime_error("unexpected argument type");
}

// 可选字段：只有出现时才覆盖默认值。
template <class T>
void read_optional(const Json& source, const char* key, T& target) {
    if (source.contains(key) && !source.at(key).is_null()) {
        target = source.at(key).get<T>();
    }
}

ktm::fvec3 read_vec3(const Json& source, const char* key, ktm::fvec3 fallback) {
    if (!source.contains(key) || source.at(key).is_null()) {
        return fallback;
    }
    const auto& array = source.at(key);
    if (!array.is_array() || array.size() != 3) {
        throw std::runtime_error(std::string(key) + " must be a 3-element array");
    }
    return ktm::fvec3{array[0].get<float>(), array[1].get<float>(), array[2].get<float>()};
}

BodyType body_from(const std::string& name) {
    if (name == "static") {
        return BodyType::Static;
    }
    if (name == "dynamic") {
        return BodyType::Dynamic;
    }
    if (name == "phantom") {
        return BodyType::Phantom;
    }
    throw std::runtime_error("body must be static, dynamic or phantom");
}

const char* body_to_string(BodyType body) {
    switch (body) {
        case BodyType::Static:
            return "static";
        case BodyType::Dynamic:
            return "dynamic";
        case BodyType::Phantom:
            return "phantom";
    }
    return "dynamic";
}

template <class T>
void read_optional(const Json& source, const char* key, std::optional<T>& target) {
    if (source.contains(key) && !source.at(key).is_null()) {
        target = source.at(key).get<T>();
    }
}

void read_color(const Json& source, const char* key, std::optional<Color4>& target) {
    if (!source.contains(key) || source.at(key).is_null()) {
        return;
    }
    const auto& array = source.at(key);
    if (!array.is_array() || array.size() != 4) {
        throw std::runtime_error(std::string(key) + " must be a 4-element array");
    }
    target = Color4{array[0].get<float>(), array[1].get<float>(), array[2].get<float>(),
                    array[3].get<float>()};
}

void read_optional_fvec3(const Json& source, const char* key, std::optional<ktm::fvec3>& target) {
    if (!source.contains(key) || source.at(key).is_null()) {
        return;
    }
    target = read_vec3(source, key, ktm::fvec3{0.0f, 0.0f, 0.0f});
}

template <class T>
void write_optional(Json& out, const char* key, const std::optional<T>& value) {
    if (value.has_value()) {
        out[key] = *value;
    }
}

}  // namespace

std::int64_t as_int(const DynamicValue& value) {
    if (const auto* integer = std::get_if<std::int64_t>(&value)) {
        return *integer;
    }
    if (const auto* number = std::get_if<double>(&value)) {
        // JS 只有 double：接受 7.0，拒绝 7.5 / NaN / inf，避免静默截断。
        if (!std::isfinite(*number) || std::trunc(*number) != *number) {
            throw std::runtime_error("expected an integer argument");
        }
        if (*number < static_cast<double>(std::numeric_limits<std::int64_t>::min()) ||
            *number > static_cast<double>(std::numeric_limits<std::int64_t>::max())) {
            throw std::runtime_error("integer is out of range");
        }
        return static_cast<std::int64_t>(*number);
    }
    throw std::runtime_error("expected an integer argument");
}

std::uint32_t as_id(const DynamicValue& value) {
    const std::int64_t number = as_int(value);
    if (number < 0 || static_cast<std::uint64_t>(number) > 0xFFFFFFFFull) {
        throw std::runtime_error("id is out of range");
    }
    return static_cast<std::uint32_t>(number);
}

double as_double(const DynamicValue& value) {
    if (const auto* number = std::get_if<double>(&value)) {
        return *number;
    }
    if (const auto* integer = std::get_if<std::int64_t>(&value)) {
        return static_cast<double>(*integer);
    }
    throw std::runtime_error("expected a numeric argument");
}

std::string as_string(const DynamicValue& value) {
    return expect<std::string>(value);
}

Json as_json(const DynamicValue& value) {
    if (const auto* text = std::get_if<JsonText>(&value)) {
        return Json::parse(text->text);
    }
    throw std::runtime_error("expected an object argument");
}

Json to_json(ktm::fvec3 value) { return Json::array({value.x, value.y, value.z}); }

ktm::fvec3 fvec3_from(const Json& value) {
    if (!value.is_array() || value.size() != 3) {
        throw std::runtime_error("vec3 must be a 3-element array");
    }
    return ktm::fvec3{value[0].get<float>(), value[1].get<float>(), value[2].get<float>()};
}

Json to_json(const EulerRadians& value) {
    return Json{{"pitch", value.pitch}, {"yaw", value.yaw}, {"roll", value.roll}};
}

EulerRadians euler_from(const Json& value) {
    EulerRadians rotation{};
    read_optional(value, "pitch", rotation.pitch);
    read_optional(value, "yaw", rotation.yaw);
    read_optional(value, "roll", rotation.roll);
    return rotation;
}

Json to_json(const Transform& value) {
    return Json{{"position", to_json(value.position)},
                {"rotation", to_json(value.rotation)},
                {"scale", to_json(value.scale)}};
}

Transform transform_from(const Json& value) {
    Transform transform{};
    transform.position = read_vec3(value, "position", transform.position);
    if (value.contains("rotation") && value.at("rotation").is_object()) {
        transform.rotation = euler_from(value.at("rotation"));
    }
    transform.scale = read_vec3(value, "scale", transform.scale);
    return transform;
}

Json to_json(const Aabb& value) {
    return Json{{"min", to_json(value.min)}, {"max", to_json(value.max)}};
}

const char* to_string(AssetState state) {
    switch (state) {
        case AssetState::Queued:
            return "queued";
        case AssetState::Loading:
            return "loading";
        case AssetState::Ready:
            return "ready";
        case AssetState::Failed:
            return "failed";
    }
    return "failed";
}

Json to_json(AssetState state) { return to_string(state); }

Json to_json(const AssetSummary& value) {
    return Json{{"ready", value.ready}, {"loading", value.loading}, {"failed", value.failed}};
}

Json to_json(const Pose& value) {
    return Json{{"position", to_json(value.position)},
                {"forward", to_json(value.forward)},
                {"world_up", to_json(value.world_up)},
                {"fov", value.fov}};
}

Pose pose_from(const Json& value) {
    Pose pose{};
    pose.position = read_vec3(value, "position", pose.position);
    pose.forward = read_vec3(value, "forward", pose.forward);
    pose.world_up = read_vec3(value, "world_up", pose.world_up);
    read_optional(value, "fov", pose.fov);
    return pose;
}

Json to_json(const View& value) {
    return Json{{"open", value.open}, {"width", value.width}, {"height", value.height}};
}

View view_from(const Json& value) {
    View view{};
    read_optional(value, "open", view.open);
    read_optional(value, "width", view.width);
    read_optional(value, "height", view.height);
    return view;
}

Json to_json(const Projection& value) {
    return Json{{"near_plane", value.near_plane},
                {"far_plane", value.far_plane},
                {"mirrored", value.mirrored}};
}

Projection projection_from(const Json& value) {
    Projection projection{};
    read_optional(value, "near_plane", projection.near_plane);
    read_optional(value, "far_plane", projection.far_plane);
    read_optional(value, "mirrored", projection.mirrored);
    return projection;
}

Json to_json(const EnvironmentDesc& value) {
    return Json{{"sun_direction", to_json(value.sun_direction)},
                {"sun_intensity", value.sun_intensity},
                {"sky_intensity", value.sky_intensity},
                {"gravity", to_json(value.gravity)},
                {"floor_y", value.floor_y},
                {"floor_restitution", value.floor_restitution},
                {"fixed_dt", value.fixed_dt}};
}

EnvironmentDesc environment_from(const Json& value) {
    EnvironmentDesc environment{};
    corona_environment_desc_default(&environment);
    environment.sun_direction = read_vec3(value, "sun_direction", environment.sun_direction);
    environment.gravity = read_vec3(value, "gravity", environment.gravity);
    read_optional(value, "sun_intensity", environment.sun_intensity);
    read_optional(value, "sky_intensity", environment.sky_intensity);
    read_optional(value, "floor_y", environment.floor_y);
    read_optional(value, "floor_restitution", environment.floor_restitution);
    read_optional(value, "fixed_dt", environment.fixed_dt);
    return environment;
}

Json to_json(const GeometryDesc& value) {
    return Json{{"model", value.model},
                {"model_id", value.model_id},
                {"import_flags", value.import_flags},
                {"scale", value.scale}};
}

GeometryDesc geometry_from(const Json& value) {
    GeometryDesc geometry{};
    corona_geometry_desc_default(&geometry);
    read_optional(value, "model", geometry.model);
    read_optional(value, "model_id", geometry.model_id);
    read_optional(value, "import_flags", geometry.import_flags);
    read_optional(value, "scale", geometry.scale);
    return geometry;
}

Json to_json(const MechanicsDesc& value) {
    return Json{{"body", body_to_string(value.body)},
                {"mass", value.mass},
                {"restitution", value.restitution},
                {"damping", value.damping},
                {"lock_linear",
                 Json::array({value.lock_linear[0], value.lock_linear[1], value.lock_linear[2]})},
                {"lock_angular",
                 Json::array({value.lock_angular[0], value.lock_angular[1], value.lock_angular[2]})}};
}

MechanicsDesc mechanics_from(const Json& value) {
    MechanicsDesc mechanics{};
    corona_mechanics_desc_default(&mechanics);
    if (value.contains("body") && value.at("body").is_string()) {
        mechanics.body = body_from(value.at("body").get<std::string>());
    }
    read_optional(value, "mass", mechanics.mass);
    read_optional(value, "restitution", mechanics.restitution);
    read_optional(value, "damping", mechanics.damping);
    if (value.contains("lock_linear") && value.at("lock_linear").is_array()) {
        const auto& array = value.at("lock_linear");
        for (std::size_t i = 0; i < array.size() && i < 3; ++i) {
            mechanics.lock_linear[i] = array[i].get<bool>();
        }
    }
    if (value.contains("lock_angular") && value.at("lock_angular").is_array()) {
        const auto& array = value.at("lock_angular");
        for (std::size_t i = 0; i < array.size() && i < 3; ++i) {
            mechanics.lock_angular[i] = array[i].get<bool>();
        }
    }
    return mechanics;
}

Json to_json(const MaterialOverride& value) {
    Json out{{"name", value.name}};
    write_optional(out, "index", value.index);
    if (value.base_color.has_value()) {
        const auto& color = *value.base_color;
        out["base_color"] = Json::array({color.r, color.g, color.b, color.a});
    }
    if (value.emissive.has_value()) {
        out["emissive"] = to_json(*value.emissive);
    }
    if (value.specular_color.has_value()) {
        out["specular_color"] = to_json(*value.specular_color);
    }
    write_optional(out, "metallic", value.metallic);
    write_optional(out, "roughness", value.roughness);
    write_optional(out, "ior", value.ior);
    write_optional(out, "specular_factor", value.specular_factor);
    write_optional(out, "normal_scale", value.normal_scale);
    write_optional(out, "occlusion_strength", value.occlusion_strength);
    write_optional(out, "clearcoat", value.clearcoat);
    write_optional(out, "clearcoat_roughness", value.clearcoat_roughness);
    write_optional(out, "transmission", value.transmission);
    write_optional(out, "anisotropic", value.anisotropic);
    write_optional(out, "unlit", value.unlit);
    write_optional(out, "double_sided", value.double_sided);
    return out;
}

MaterialOverride material_from(const Json& value) {
    MaterialOverride material{};
    read_optional(value, "name", material.name);
    if (value.contains("index") && !value.at("index").is_null()) {
        material.index = value.at("index").get<std::uint32_t>();
    }
    read_color(value, "base_color", material.base_color);
    read_optional_fvec3(value, "emissive", material.emissive);
    read_optional_fvec3(value, "specular_color", material.specular_color);
    read_optional(value, "metallic", material.metallic);
    read_optional(value, "roughness", material.roughness);
    read_optional(value, "ior", material.ior);
    read_optional(value, "specular_factor", material.specular_factor);
    read_optional(value, "normal_scale", material.normal_scale);
    read_optional(value, "occlusion_strength", material.occlusion_strength);
    read_optional(value, "clearcoat", material.clearcoat);
    read_optional(value, "clearcoat_roughness", material.clearcoat_roughness);
    read_optional(value, "transmission", material.transmission);
    read_optional(value, "anisotropic", material.anisotropic);
    read_optional(value, "unlit", material.unlit);
    read_optional(value, "double_sided", material.double_sided);
    return material;
}

Json to_json(const CameraDesc& value) {
    return Json{{"pose", to_json(value.pose)},
                {"view", to_json(value.view)},
                {"projection", to_json(value.projection)}};
}

CameraDesc camera_desc_from(const Json& value) {
    CameraDesc camera{};
    corona_camera_desc_default(&camera);
    if (value.contains("pose") && value.at("pose").is_object()) {
        camera.pose = pose_from(value.at("pose"));
    }
    if (value.contains("view") && value.at("view").is_object()) {
        camera.view = view_from(value.at("view"));
    }
    if (value.contains("projection") && value.at("projection").is_object()) {
        camera.projection = projection_from(value.at("projection"));
    }
    return camera;
}

Json to_json(const ActorDesc& value) {
    Json out{{"name", value.name},
             {"guid", value.guid},
             {"transform", to_json(value.transform)},
             {"visible", value.visible}};
    if (value.geometry.has_value()) {
        out["geometry"] = to_json(*value.geometry);
    }
    if (value.mechanics.has_value()) {
        out["mechanics"] = to_json(*value.mechanics);
    }
    out["materials"] = Json::array();
    for (const auto& material : value.materials) {
        out["materials"].push_back(to_json(material));
    }
    return out;
}

ActorDesc actor_desc_from(const Json& value) {
    ActorDesc actor{};
    corona_actor_desc_default(&actor);
    read_optional(value, "name", actor.name);
    read_optional(value, "guid", actor.guid);
    read_optional(value, "visible", actor.visible);
    if (value.contains("transform") && value.at("transform").is_object()) {
        actor.transform = transform_from(value.at("transform"));
    }
    if (value.contains("geometry") && value.at("geometry").is_object()) {
        actor.geometry = geometry_from(value.at("geometry"));
    }
    if (value.contains("mechanics") && value.at("mechanics").is_object()) {
        actor.mechanics = mechanics_from(value.at("mechanics"));
    }
    if (value.contains("materials") && value.at("materials").is_array()) {
        actor.materials.clear();
        for (const auto& entry : value.at("materials")) {
            actor.materials.push_back(material_from(entry));
        }
    }
    return actor;
}

}  // namespace Corona::Sdk::Bridge