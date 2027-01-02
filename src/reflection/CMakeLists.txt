add_library(corona_reflection STATIC
    core/registry.cpp
    core/invocation.cpp
    ../abi/reflection/api.cpp
    ../abi/reflection/api_metadata.cpp
)
add_library(corona::reflection ALIAS corona_reflection)
target_include_directories(corona_reflection PUBLIC "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include")
target_compile_features(corona_reflection PUBLIC cxx_std_20)
target_link_libraries(corona_reflection PUBLIC nlohmann_json::nlohmann_json pfr::pfr EnTT::EnTT)

add_subdirectory(javascript)
add_library(corona_editor_reflection STATIC EXCLUDE_FROM_ALL host/editor_reflection.cpp)
add_library(corona::editor_reflection ALIAS corona_editor_reflection)
target_link_libraries(corona_editor_reflection PUBLIC corona::javascript_binding PRIVATE corona::reflection)
