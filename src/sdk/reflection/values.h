#pragma once

#include <CoronaEngine.h>
#include <services/reflection/aggregate.h>

#include <algorithm>
#include <type_traits>

namespace Corona::Sdk::SceneReflection {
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

}  // namespace Corona::Sdk::SceneReflection
