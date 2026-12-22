#pragma once

// SDK 结构体 ↔ JSON。纯数据转换，不依赖 CEF，也不调用引擎；单独成模块以便脱离 UI 测试。

#include <CoronaEngine.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>

namespace Corona::Sdk::Bridge {

using Json = nlohmann::json;

Json to_json(ktm::fvec3 value);
ktm::fvec3 fvec3_from(const Json& value);

Json to_json(const EulerRadians& value);
EulerRadians euler_from(const Json& value);

Json to_json(const Transform& value);
Transform transform_from(const Json& value);

Json to_json(const Aabb& value);

const char* to_string(AssetState state);
Json to_json(AssetState state);
Json to_json(const AssetSummary& value);

Json to_json(const Pose& value);
Pose pose_from(const Json& value);

Json to_json(const View& value);
View view_from(const Json& value);

Json to_json(const Projection& value);
Projection projection_from(const Json& value);

Json to_json(const EnvironmentDesc& value);
EnvironmentDesc environment_from(const Json& value);

Json to_json(const GeometryDesc& value);
GeometryDesc geometry_from(const Json& value);

Json to_json(const MechanicsDesc& value);
MechanicsDesc mechanics_from(const Json& value);
Json to_json(const MechanicsState& value);
MechanicsState mechanics_state_from(const Json& value);

Json to_json(const MaterialOverride& value);
MaterialOverride material_from(const Json& value);

Json to_json(const CameraDesc& value);
CameraDesc camera_desc_from(const Json& value);

Json to_json(const AnimationClipInfo& value);
Json to_json(const AnimationState& value);

Json to_json(const ActorDesc& value);
ActorDesc actor_desc_from(const Json& value);

}  // namespace Corona::Sdk::Bridge