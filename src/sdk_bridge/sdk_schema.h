#pragma once

// JSON <-> SDK value conversion, driven by per-type `schema` declarations instead of generated
// code. There is no build step and no second copy of the wire keys: `schema<T>` is the only
// description, `encode_json` / `decode_json` walk it, and the field kinds are inferred from the
// C++ types.
//
// This is also the seam a reflection pass would use: replace the `schema<T>` specialisations with
// reflection-derived ones and every consumer (JSON today, a C ABI or a language binding later)
// keeps working.

#include "sdk_json.h"

#include <CoronaEngine.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace Corona::Host::Bridge {

template <class Owner, class Member>
struct field_descriptor {
    const char* name;
    Member Owner::* member;
};

template <class Owner, class Member>
constexpr field_descriptor<Owner, Member> field(const char* name, Member Owner::* member) {
    return field_descriptor<Owner, Member>{name, member};
}

/// Declared once per exported type: the JSON key, the member, and (optionally) a defaults hook.
template <class T>
struct schema;

inline BodyType body_from(const std::string& name) {
    if (name == "static") {
        return BodyType::Static;
    }
    if (name == "dynamic") {
        return BodyType::Dynamic;
    }
    if (name == "phantom") {
        return BodyType::Phantom;
    }
    if (name == "kinematic") {
        return BodyType::Kinematic;
    }
    throw std::runtime_error("body must be static, dynamic, kinematic or phantom");
}

inline const char* body_to_string(BodyType body) {
    switch (body) {
        case BodyType::Static:
            return "static";
        case BodyType::Dynamic:
            return "dynamic";
        case BodyType::Phantom:
            return "phantom";
        case BodyType::Kinematic:
            return "kinematic";
    }
    return "dynamic";
}

// The overload set is forward-declared so the optional/vector/struct templates can call each
// other regardless of definition order (two-phase lookup).
inline bool encode_into(Json& out, float value);
inline bool encode_into(Json& out, double value);
inline bool encode_into(Json& out, int value);
inline bool encode_into(Json& out, std::uint32_t value);
inline bool encode_into(Json& out, std::uint64_t value);
inline bool encode_into(Json& out, bool value);
inline bool encode_into(Json& out, const std::string& value);
inline bool encode_into(Json& out, ktm::fvec3 value);
inline bool encode_into(Json& out, Color4 value);
inline bool encode_into(Json& out, const std::array<float, 9>& value);
inline bool encode_into(Json& out, BodyType value);
template <std::size_t N>
bool encode_into(Json& out, const bool (&value)[N]);
template <class T>
bool encode_into(Json& out, const std::optional<T>& value);
template <class T>
bool encode_into(Json& out, const std::vector<T>& value);
template <class T>
bool encode_into(Json& out, const T& value);

inline bool decode_into(const Json& in, float& out);
inline bool decode_into(const Json& in, double& out);
inline bool decode_into(const Json& in, int& out);
inline bool decode_into(const Json& in, std::uint32_t& out);
inline bool decode_into(const Json& in, std::uint64_t& out);
inline bool decode_into(const Json& in, bool& out);
inline bool decode_into(const Json& in, std::string& out);
inline bool decode_into(const Json& in, ktm::fvec3& out);
inline bool decode_into(const Json& in, Color4& out);
inline bool decode_into(const Json& in, std::array<float, 9>& out);
inline bool decode_into(const Json& in, BodyType& out);
template <std::size_t N>
bool decode_into(const Json& in, bool (&out)[N]);
template <class T>
bool decode_into(const Json& in, std::optional<T>& out);
template <class T>
bool decode_into(const Json& in, std::vector<T>& out);
template <class T>
bool decode_into(const Json& in, T& out);

// ----------------------------------------------------------------------------
// Encoding. `false` means "omit this key" (an unset optional).
// ----------------------------------------------------------------------------

inline bool encode_into(Json& out, float value) {
    out = value;
    return true;
}
inline bool encode_into(Json& out, double value) {
    out = value;
    return true;
}
inline bool encode_into(Json& out, int value) {
    out = value;
    return true;
}
inline bool encode_into(Json& out, std::uint32_t value) {
    out = value;
    return true;
}
inline bool encode_into(Json& out, std::uint64_t value) {
    out = value;
    return true;
}
inline bool encode_into(Json& out, bool value) {
    out = value;
    return true;
}
inline bool encode_into(Json& out, const std::string& value) {
    out = value;
    return true;
}
inline bool encode_into(Json& out, ktm::fvec3 value) {
    out = Json::array({value.x, value.y, value.z});
    return true;
}
inline bool encode_into(Json& out, Color4 value) {
    out = Json::array({value.r, value.g, value.b, value.a});
    return true;
}
inline bool encode_into(Json& out, const std::array<float, 9>& value) {
    out = value;
    return true;
}
inline bool encode_into(Json& out, BodyType value) {
    out = body_to_string(value);
    return true;
}
template <std::size_t N>
bool encode_into(Json& out, const bool (&value)[N]) {
    out = Json::array();
    for (std::size_t i = 0; i < N; ++i) {
        out.push_back(value[i]);
    }
    return true;
}
template <class T>
bool encode_into(Json& out, const std::optional<T>& value) {
    if (!value.has_value()) {
        return false;
    }
    return encode_into(out, *value);
}
template <class T>
bool encode_into(Json& out, const std::vector<T>& value) {
    out = Json::array();
    for (const auto& entry : value) {
        Json item;
        encode_into(item, entry);
        out.push_back(std::move(item));
    }
    return true;
}
template <class Owner, class Member>
void encode_field(Json& object, const Owner& owner,
                  const field_descriptor<Owner, Member>& descriptor) {
    Json value;
    if (encode_into(value, owner.*(descriptor.member))) {
        object[descriptor.name] = std::move(value);
    }
}
template <class T>
bool encode_into(Json& out, const T& value) {
    Json object = Json::object();
    std::apply([&](const auto&... descriptor) { (encode_field(object, value, descriptor), ...); },
               schema<T>::fields);
    out = std::move(object);
    return true;
}

// ----------------------------------------------------------------------------
// Decoding. A field is only touched when it is present and not null; a nested
// object only when the JSON value is an object, an array only when it is an
// array. That is the same tolerance the hand-written layer had.
// ----------------------------------------------------------------------------

inline bool decode_into(const Json& in, float& out) {
    out = in.get<float>();
    return true;
}
inline bool decode_into(const Json& in, double& out) {
    out = in.get<double>();
    return true;
}
inline bool decode_into(const Json& in, int& out) {
    out = in.get<int>();
    return true;
}
inline bool decode_into(const Json& in, std::uint32_t& out) {
    out = in.get<std::uint32_t>();
    return true;
}
inline bool decode_into(const Json& in, std::uint64_t& out) {
    out = in.get<std::uint64_t>();
    return true;
}
inline bool decode_into(const Json& in, bool& out) {
    out = in.get<bool>();
    return true;
}
inline bool decode_into(const Json& in, std::string& out) {
    out = in.get<std::string>();
    return true;
}
inline bool decode_into(const Json& in, ktm::fvec3& out) {
    if (!in.is_array() || in.size() != 3) {
        throw std::runtime_error("vec3 must be a 3-element array");
    }
    out = ktm::fvec3{in[0].get<float>(), in[1].get<float>(), in[2].get<float>()};
    return true;
}
inline bool decode_into(const Json& in, Color4& out) {
    if (!in.is_array() || in.size() != 4) {
        throw std::runtime_error("color must be a 4-element array");
    }
    out = Color4{in[0].get<float>(), in[1].get<float>(), in[2].get<float>(), in[3].get<float>()};
    return true;
}
inline bool decode_into(const Json& in, std::array<float, 9>& out) {
    if (!in.is_array() || in.size() != out.size()) {
        throw std::runtime_error("texture uv must be a 9-element array");
    }
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (!in[i].is_number() || !std::isfinite(in[i].get<float>())) {
            throw std::runtime_error("texture uv must contain finite numbers");
        }
        out[i] = in[i].get<float>();
    }
    return true;
}
inline bool decode_into(const Json& in, BodyType& out) {
    if (!in.is_string()) {
        return false;
    }
    out = body_from(in.get<std::string>());
    return true;
}
template <std::size_t N>
bool decode_into(const Json& in, bool (&out)[N]) {
    if (!in.is_array()) {
        return false;
    }
    for (std::size_t i = 0; i < in.size() && i < N; ++i) {
        out[i] = in[i].get<bool>();
    }
    return true;
}
template <class T>
bool decode_into(const Json& in, std::optional<T>& out) {
    T value{};
    if (!decode_into(in, value)) {
        return false;
    }
    out = std::move(value);
    return true;
}
template <class T>
bool decode_into(const Json& in, std::vector<T>& out) {
    if (!in.is_array()) {
        return false;
    }
    out.clear();
    for (const auto& entry : in) {
        T item{};
        decode_into(entry, item);
        out.push_back(std::move(item));
    }
    return true;
}
template <class Owner, class Member>
void decode_field(const Json& object, Owner& owner,
                  const field_descriptor<Owner, Member>& descriptor) {
    if (!object.contains(descriptor.name)) {
        return;
    }
    const auto& value = object.at(descriptor.name);
    if (value.is_null()) {
        return;
    }
    decode_into(value, owner.*(descriptor.member));
}
template <class T>
bool decode_into(const Json& in, T& out) {
    if (!in.is_object()) {
        return false;
    }
    T value{};
    if constexpr (requires { schema<T>::defaults(value); }) {
        schema<T>::defaults(value);
    }
    std::apply([&](const auto&... descriptor) { (decode_field(in, value, descriptor), ...); },
               schema<T>::fields);
    out = std::move(value);
    return true;
}

// ----------------------------------------------------------------------------
// Type descriptions
// ----------------------------------------------------------------------------

template <>
struct schema<EulerRadians> {
    static constexpr auto fields = std::tuple{
        field("pitch", &EulerRadians::pitch),
        field("yaw", &EulerRadians::yaw),
        field("roll", &EulerRadians::roll),
    };
};

template <>
struct schema<Transform> {
    static constexpr auto fields = std::tuple{
        field("position", &Transform::position),
        field("rotation", &Transform::rotation),
        field("scale", &Transform::scale),
    };
};

template <>
struct schema<Aabb> {
    static constexpr auto fields = std::tuple{
        field("min", &Aabb::min),
        field("max", &Aabb::max),
    };
};

template <>
struct schema<AssetSummary> {
    static constexpr auto fields = std::tuple{
        field("ready", &AssetSummary::ready),
        field("loading", &AssetSummary::loading),
        field("failed", &AssetSummary::failed),
    };
};

template <>
struct schema<Pose> {
    static constexpr auto fields = std::tuple{
        field("position", &Pose::position),
        field("forward", &Pose::forward),
        field("world_up", &Pose::world_up),
        field("fov", &Pose::fov),
    };
};

template <>
struct schema<View> {
    static constexpr auto fields = std::tuple{
        field("open", &View::open),
        field("width", &View::width),
        field("height", &View::height),
    };
};

template <>
struct schema<Projection> {
    static constexpr auto fields = std::tuple{
        field("near_plane", &Projection::near_plane),
        field("far_plane", &Projection::far_plane),
        field("mirrored", &Projection::mirrored),
    };
};

template <>
struct schema<EnvironmentDesc> {
    static void defaults(EnvironmentDesc& value) { corona_environment_desc_default(&value); }
    static constexpr auto fields = std::tuple{
        field("sun_direction", &EnvironmentDesc::sun_direction),
        field("sun_intensity", &EnvironmentDesc::sun_intensity),
        field("sky_intensity", &EnvironmentDesc::sky_intensity),
        field("gravity", &EnvironmentDesc::gravity),
        field("floor_y", &EnvironmentDesc::floor_y),
        field("floor_restitution", &EnvironmentDesc::floor_restitution),
        field("fixed_dt", &EnvironmentDesc::fixed_dt),
    };
};

template <>
struct schema<GeometryDesc> {
    static void defaults(GeometryDesc& value) { corona_geometry_desc_default(&value); }
    static constexpr auto fields = std::tuple{
        field("model", &GeometryDesc::model),
        field("model_id", &GeometryDesc::model_id),
        field("import_flags", &GeometryDesc::import_flags),
        field("scale", &GeometryDesc::scale),
    };
};

template <>
struct schema<MechanicsDesc> {
    static void defaults(MechanicsDesc& value) { corona_mechanics_desc_default(&value); }
    static constexpr auto fields = std::tuple{
        field("body", &MechanicsDesc::body),
        field("mass", &MechanicsDesc::mass),
        field("restitution", &MechanicsDesc::restitution),
        field("damping", &MechanicsDesc::damping),
        field("lock_linear", &MechanicsDesc::lock_linear),
        field("lock_angular", &MechanicsDesc::lock_angular),
    };
};

template <>
struct schema<MechanicsState> {
    static constexpr auto fields = std::tuple{
        field("body", &MechanicsState::body),
        field("mass", &MechanicsState::mass),
        field("restitution", &MechanicsState::restitution),
        field("damping", &MechanicsState::damping),
        field("lock_linear", &MechanicsState::lock_linear),
        field("lock_angular", &MechanicsState::lock_angular),
    };
};

template <>
struct schema<MaterialOverride> {
    static constexpr auto fields = std::tuple{
        field("name", &MaterialOverride::name),
        field("index", &MaterialOverride::index),
        field("base_color", &MaterialOverride::base_color),
        field("emissive", &MaterialOverride::emissive),
        field("specular_color", &MaterialOverride::specular_color),
        field("metallic", &MaterialOverride::metallic),
        field("roughness", &MaterialOverride::roughness),
        field("ior", &MaterialOverride::ior),
        field("specular_factor", &MaterialOverride::specular_factor),
        field("normal_scale", &MaterialOverride::normal_scale),
        field("occlusion_strength", &MaterialOverride::occlusion_strength),
        field("clearcoat", &MaterialOverride::clearcoat),
        field("clearcoat_roughness", &MaterialOverride::clearcoat_roughness),
        field("transmission", &MaterialOverride::transmission),
        field("anisotropic", &MaterialOverride::anisotropic),
        field("unlit", &MaterialOverride::unlit),
        field("double_sided", &MaterialOverride::double_sided),
    };
};

template <>
struct schema<CameraDesc> {
    static void defaults(CameraDesc& value) { corona_camera_desc_default(&value); }
    static constexpr auto fields = std::tuple{
        field("pose", &CameraDesc::pose),
        field("view", &CameraDesc::view),
        field("projection", &CameraDesc::projection),
    };
};

template <>
struct schema<MaterialTexture> {
    static constexpr auto fields = std::tuple{
        field("path", &MaterialTexture::path),
        field("encoding", &MaterialTexture::encoding),
        field("resource_id", &MaterialTexture::resource_id),
        field("uv", &MaterialTexture::uv),
        field("wrap", &MaterialTexture::wrap),
        field("filter", &MaterialTexture::filter),
    };
};

template <>
struct schema<MaterialSlot> {
    static constexpr auto fields = std::tuple{
        field("constant", &MaterialSlot::constant),
        field("texture", &MaterialSlot::texture),
        field("texture_sqrt", &MaterialSlot::texture_sqrt),
    };
};

template <>
struct schema<PrincipledDesc> {
    static constexpr auto fields = std::tuple{
        field("material", &PrincipledDesc::material),
        field("index", &PrincipledDesc::index),
        field("base_color", &PrincipledDesc::base_color),
        field("roughness", &PrincipledDesc::roughness),
        field("metallic", &PrincipledDesc::metallic),
        field("transmission", &PrincipledDesc::transmission),
        field("coat", &PrincipledDesc::coat),
        field("coat_roughness", &PrincipledDesc::coat_roughness),
        field("normal", &PrincipledDesc::normal),
        field("emission", &PrincipledDesc::emission),
        field("two_sided", &PrincipledDesc::two_sided),
    };
};

template <>
struct schema<ActorDesc> {
    static void defaults(ActorDesc& value) { corona_actor_desc_default(&value); }
    static constexpr auto fields = std::tuple{
        field("name", &ActorDesc::name),
        field("guid", &ActorDesc::guid),
        field("transform", &ActorDesc::transform),
        field("visible", &ActorDesc::visible),
        field("geometry", &ActorDesc::geometry),
        field("mechanics", &ActorDesc::mechanics),
        field("materials", &ActorDesc::materials),
        field("appearance", &ActorDesc::appearance),
    };
};

template <>
struct schema<AnimationClipInfo> {
    static constexpr auto fields = std::tuple{
        field("id", &AnimationClipInfo::id),
        field("name", &AnimationClipInfo::name),
        field("duration_seconds", &AnimationClipInfo::duration_seconds),
    };
};

template <>
struct schema<AnimationState> {
    static constexpr auto fields = std::tuple{
        field("clips", &AnimationState::clips),
        field("current_clip", &AnimationState::current_clip),
        field("target_clip", &AnimationState::target_clip),
        field("time_seconds", &AnimationState::time_seconds),
        field("transition_weight", &AnimationState::transition_weight),
        field("speed_scale", &AnimationState::speed_scale),
        field("paused", &AnimationState::paused),
        field("loop", &AnimationState::loop),
        field("finished", &AnimationState::finished),
        field("load_status", &AnimationState::load_status),
        field("load_error", &AnimationState::load_error),
    };
};

// ----------------------------------------------------------------------------
// Entry points used by sdk_json.cpp; they keep the public `to_json` / `*_from`
// names the tests and the bridge already use.
// ----------------------------------------------------------------------------

template <class T>
Json encode_json(const T& value) {
    Json out;
    encode_into(out, value);
    return out;
}

template <class T>
T decode_json(const Json& in) {
    T result{};
    decode_into(in, result);
    return result;
}

}  // namespace Corona::Host::Bridge
