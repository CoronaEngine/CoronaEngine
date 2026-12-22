#include "sdk_json.h"

#include "sdk_schema.h"

#include <stdexcept>
#include <string>

namespace Corona::Sdk::Bridge {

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
