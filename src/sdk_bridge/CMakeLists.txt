# Editor/host integration is split into two targets so engine-facing bridge code can move to
# the C ABI without dragging the editor mailbox or host services along.
#
# - corona_engine_bridge: engine/scene/actor/camera/model bridge over the engine SDK.
# - corona_editor_bridge: editor signal mailbox and editor-only host methods.
# - corona_sdk_bridge: facade preserving the existing install()/uninstall() entry point.

add_library(corona_engine_bridge STATIC
    engine_bridge.cpp
    engine_bridge.h
    sdk_json.cpp
    sdk_json.h
    sdk_schema.h
)
add_library(corona::engine_bridge ALIAS corona_engine_bridge)
target_include_directories(corona_engine_bridge
    PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
           ${CMAKE_CURRENT_SOURCE_DIR}
    PRIVATE ${PROJECT_SOURCE_DIR}/src
)
target_compile_features(corona_engine_bridge PUBLIC cxx_std_20)
target_link_libraries(corona_engine_bridge
    PUBLIC corona::sdk_full
    PRIVATE CoronaEngine
            nlohmann_json::nlohmann_json
            Horizon::logging
)

add_library(corona_editor_bridge STATIC
    editor_bridge.cpp
    editor_bridge.h
)
add_library(corona::editor_bridge ALIAS corona_editor_bridge)
target_include_directories(corona_editor_bridge
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    PRIVATE ${PROJECT_SOURCE_DIR}/src
)
target_compile_features(corona_editor_bridge PUBLIC cxx_std_20)
target_link_libraries(corona_editor_bridge
    PRIVATE corona::dynamic_binding
            nlohmann_json::nlohmann_json
            Horizon::logging
)

add_library(corona_sdk_bridge STATIC
    sdk_bridge.cpp
    sdk_bridge.h
)
add_library(corona::sdk_bridge ALIAS corona_sdk_bridge)
target_include_directories(corona_sdk_bridge
    PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
           ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_features(corona_sdk_bridge PUBLIC cxx_std_20)
target_link_libraries(corona_sdk_bridge
    PUBLIC corona_engine_bridge
           corona_editor_bridge
)
