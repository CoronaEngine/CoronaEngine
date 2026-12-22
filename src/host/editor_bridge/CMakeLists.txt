add_library(corona_editor_host STATIC
    editor_bridge.cpp
    editor_host.h
)

add_library(corona::host::editor ALIAS corona_editor_host)

target_include_directories(corona_editor_host
    PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>
)

target_compile_features(corona_editor_host PUBLIC cxx_std_20)

target_link_libraries(corona_editor_host
    PUBLIC corona::dynamic_binding
           corona::host_services
           nlohmann_json::nlohmann_json
)
