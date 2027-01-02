add_library(corona_plugin_host STATIC
    plugin_host.cpp
    ../../reflection/host/script_api.cpp
    ../../reflection/host/plugin_functions.cpp
)
add_library(corona::host::plugin_host ALIAS corona_plugin_host)

target_include_directories(corona_plugin_host PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_compile_features(corona_plugin_host PUBLIC cxx_std_20)
target_link_libraries(corona_plugin_host
    PUBLIC corona::engine
    PRIVATE corona::reflection corona::host_services
)
# A standalone plugin consumes only C headers, with no engine link dependency.
add_library(corona_plugin_sdk INTERFACE)
set_target_properties(corona_plugin_sdk PROPERTIES EXPORT_NAME Plugin)
target_include_directories(corona_plugin_sdk INTERFACE "$<INSTALL_INTERFACE:include>")
install(TARGETS corona_plugin_sdk EXPORT CoronaPluginTargets COMPONENT corona-plugin-sdk)
install(EXPORT CoronaPluginTargets FILE CoronaPluginConfig.cmake NAMESPACE Corona::
        DESTINATION lib/cmake/CoronaPlugin COMPONENT corona-plugin-sdk)
install(FILES "${PROJECT_SOURCE_DIR}/include/CoronaEngineC.h"
        DESTINATION include COMPONENT corona-plugin-sdk)
install(FILES "${PROJECT_SOURCE_DIR}/src/abi/services/plugin_reflection.h"
        DESTINATION include/corona COMPONENT corona-plugin-sdk)
