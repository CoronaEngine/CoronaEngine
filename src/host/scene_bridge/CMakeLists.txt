# Compile one registration implementation for both runtime compositions.
# Its SDK symbols are resolved by the owning runtime at final link time.
add_library(corona_scene_reflection OBJECT
    scene_bridge.cpp
    scene_bridge.h
    sdk_json.cpp
    sdk_json.h
    sdk_schema.h
)
target_include_directories(corona_scene_reflection
    PRIVATE $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    PRIVATE ${PROJECT_SOURCE_DIR}/src/sdk ${PROJECT_SOURCE_DIR}/src
)

target_compile_features(corona_scene_reflection PUBLIC cxx_std_20)

# The SDK registration table can exceed MSVC's COFF section limit with debug info.
if(MSVC)
    set_source_files_properties(scene_bridge.cpp PROPERTIES COMPILE_OPTIONS "/bigobj")
endif()

target_link_libraries(corona_scene_reflection
    PRIVATE ktm::ktm
            Horizon::ocarina-include
            corona::reflection
            nlohmann_json::nlohmann_json
)
set_target_properties(corona_scene_reflection PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)

target_link_libraries(corona_sdk PRIVATE corona_scene_reflection)
add_library(corona_scene_bridge STATIC)
add_library(corona::scene_bridge ALIAS corona_scene_bridge)
target_link_libraries(corona_scene_bridge PUBLIC corona::sdk_full PRIVATE corona_scene_reflection)
