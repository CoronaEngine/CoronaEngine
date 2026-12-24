#pragma once

// The compatibility JSON bridge and runtime reflection share the same SDK field view.
#include <services/reflection/aggregate.h>
#include "sdk_json.h"

#include <CoronaEngine.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <algorithm>
#include <type_traits>
#include <utility>
#include <vector>

namespace Corona::Sdk::Bridge {

struct SdkFields : Reflection::AggregateFields {
    template <class T, class Visit>
    static void each(Visit visit) {
        Reflection::AggregateFields::each<T>([&]<class Field>(Field field) {
            if constexpr (std::is_same_v<typename Field::Type, CoronaHeader> ||
                          (std::is_same_v<T, SoundDesc> && Field::name == "source")) {
                // The host owns the ABI header. play_sound accepts the source separately.
            } else if constexpr (std::is_same_v<T, ActorDesc> &&
                                 (Field::name == "materials" || Field::name == "mechanics")) {
                // Preserve the published order independently of the native layout.
                constexpr auto names = boost::pfr::names_as_array<T>();
                constexpr auto index = [](const auto& fields, std::string_view key) {
                    return std::find(fields.begin(), fields.end(), key) - fields.begin();
                };
                constexpr auto a = index(names, "materials");
                constexpr auto b = index(names, "mechanics");
                static_assert(a < names.size() && b < names.size());
                constexpr bool first = (Field::name == "materials") == (a < b);
                visit(Reflection::AggregateField<T, first ? b : a>{});
            } else {
                visit(field);
            }
        });
    }
};

template <class T>
T make_desc() {
    T value{};
    if constexpr (std::is_same_v<T, ActorDesc>) corona_actor_desc_default(&value);
    else if constexpr (std::is_same_v<T, GeometryDesc>) corona_geometry_desc_default(&value);
    else if constexpr (std::is_same_v<T, MechanicsDesc>) corona_mechanics_desc_default(&value);
    else if constexpr (std::is_same_v<T, EnvironmentDesc>) corona_environment_desc_default(&value);
    else if constexpr (std::is_same_v<T, CameraDesc>) corona_camera_desc_default(&value);
    else if constexpr (std::is_same_v<T, SoundDesc>) corona_sound_desc_default(&value);
    return value;
}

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
bool encode_into(Json& out, const std::array<bool, N>& value);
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
bool decode_into(const Json& in, std::array<bool, N>& out);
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
bool encode_into(Json& out, const std::array<bool, N>& value) {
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
template <class T>
bool encode_into(Json& out, const T& value) {
    Json object = Json::object();
    SdkFields::each<T>([&](auto field) {
        Json item;
        if (encode_into(item, field(value))) object[std::string(field.name)] = std::move(item);
    });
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
bool decode_into(const Json& in, std::array<bool, N>& out) {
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
template <class T>
bool decode_into(const Json& in, T& out) {
    if (!in.is_object()) return false;
    auto value = make_desc<T>();
    SdkFields::each<T>([&](auto field) {
        auto it = in.find(field.name);
        if (it != in.end() && !it->is_null()) decode_into(*it, field(value));
    });
    out = std::move(value);
    return true;
}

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

}  // namespace Corona::Sdk::Bridge
