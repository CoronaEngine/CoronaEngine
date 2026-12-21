#include "sdk_json.h"

#include "sdk_schema.h"

#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

namespace Corona::Sdk::Bridge {

using Corona::DynamicBinding::DynamicValue;
using Corona::DynamicBinding::JsonText;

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
    if (const auto* text = std::get_if<std::string>(&value)) {
        return *text;
    }
    throw std::runtime_error("unexpected argument type");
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

Json to_json(const EulerRadians& value) { return encode_json(value); }
EulerRadians euler_from(const Json& value) { return decode_json<EulerRadians>(value); }

Json to_json(const Transform& value) { return encode_json(value); }
Transform transform_from(const Json& value) { return decode_json<Transform>(value); }

Json to_json(const Aabb& value) { return encode_json(value); }

Json to_json(const AssetSummary& value) { return encode_json(value); }

Json to_json(const Pose& value) { return encode_json(value); }
Pose pose_from(const Json& value) { return decode_json<Pose>(value); }

Json to_json(const View& value) { return encode_json(value); }
View view_from(const Json& value) { return decode_json<View>(value); }

Json to_json(const Projection& value) { return encode_json(value); }
Projection projection_from(const Json& value) { return decode_json<Projection>(value); }

Json to_json(const EnvironmentDesc& value) { return encode_json(value); }
EnvironmentDesc environment_from(const Json& value) { return decode_json<EnvironmentDesc>(value); }

Json to_json(const GeometryDesc& value) { return encode_json(value); }
GeometryDesc geometry_from(const Json& value) { return decode_json<GeometryDesc>(value); }

Json to_json(const MechanicsDesc& value) { return encode_json(value); }
MechanicsDesc mechanics_from(const Json& value) { return decode_json<MechanicsDesc>(value); }
Json to_json(const MechanicsState& value) { return encode_json(value); }
MechanicsState mechanics_state_from(const Json& value) {
    return decode_json<MechanicsState>(value);
}

Json to_json(const MaterialOverride& value) { return encode_json(value); }
MaterialOverride material_from(const Json& value) { return decode_json<MaterialOverride>(value); }

Json to_json(const CameraDesc& value) { return encode_json(value); }
CameraDesc camera_desc_from(const Json& value) { return decode_json<CameraDesc>(value); }

Json to_json(const AnimationClipInfo& value) { return encode_json(value); }
Json to_json(const AnimationState& value) { return encode_json(value); }

Json to_json(const ActorDesc& value) { return encode_json(value); }
ActorDesc actor_desc_from(const Json& value) { return decode_json<ActorDesc>(value); }

}  // namespace Corona::Sdk::Bridge
