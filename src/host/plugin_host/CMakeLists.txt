add_library(corona_plugin_host STATIC
    plugin_host.cpp
    ../../reflection/host/script_api.cpp
)
add_library(corona::host::plugin_host ALIAS corona_plugin_host)

target_include_directories(corona_plugin_host PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_compile_features(corona_plugin_host PUBLIC cxx_std_20)
target_link_libraries(corona_plugin_host
    PUBLIC corona::engine
    PRIVATE corona::reflection corona::host_services
)
