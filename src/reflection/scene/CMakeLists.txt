# Both SDK compositions embed the same reflection descriptors and object store.
add_library(corona_scene_reflection OBJECT objects.cpp values.cpp registration.cpp)
target_include_directories(corona_scene_reflection PRIVATE
    "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/src/sdk" "${PROJECT_SOURCE_DIR}/src")
target_compile_features(corona_scene_reflection PRIVATE cxx_std_20)
target_link_libraries(corona_scene_reflection PRIVATE ktm::ktm Horizon::ocarina-include corona::reflection)
set_target_properties(corona_scene_reflection PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
if(MSVC)
    target_compile_options(corona_scene_reflection PRIVATE /bigobj)
endif()
target_link_libraries(corona_sdk PRIVATE corona_scene_reflection)
target_link_libraries(corona_sdk_full PRIVATE corona_scene_reflection)
