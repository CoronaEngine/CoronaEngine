include(sdk.cmake)

# The standalone HTML tests also link this backend directly.
add_library(corona_html_service STATIC
    html/html_host.cpp
    html/html_service.cpp
    html/html_scheduler.cpp
    html/cef/async_script_calls.cpp
    html/cef/cef_app.cpp
    html/cef/cef_client.cpp
    html/cef/cef_input.cpp
    html/cef/cef_osr_mode.cpp
    html/cef/cef_runtime.cpp
    html/cef/cef_shared_texture_probe.cpp
    html/cef/dynamic_bridge.cpp
    html/cef/popup_overlay.cpp
)
set_property(TARGET corona_html_service PROPERTY CORONA_CEF_ROOT "${CEF_ROOT}")
target_compile_features(corona_html_service PUBLIC cxx_std_20)
target_include_directories(corona_html_service
    PUBLIC ${PROJECT_SOURCE_DIR}/src/shared ${CMAKE_CURRENT_SOURCE_DIR}
    PRIVATE ${PROJECT_SOURCE_DIR}/src/concurrency ${PROJECT_SOURCE_DIR}/src/utils
            ${CMAKE_CURRENT_SOURCE_DIR}/html ${CEF_INCLUDE_DIR} ${CEF_ROOT}
)
target_link_libraries(corona_html_service PUBLIC nlohmann_json::nlohmann_json)
target_link_libraries(corona_html_service PRIVATE
    Horizon::logging
    ${CEF_LINK_LIBRARIES}
)
if(WIN32)
    # CEF wrapper and shared-texture probe.
    target_link_libraries(corona_html_service PRIVATE
        comctl32 crypt32 delayimp gdi32 rpcrt4 shlwapi wintrust ws2_32
        d3d11 dxgi
    )
else()
    find_package(Threads REQUIRED)
    target_link_libraries(corona_html_service PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
endif()

add_library(corona_cef_plugin MODULE plugin_entry.cpp)
target_include_directories(corona_cef_plugin PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src/host/services)
target_link_libraries(corona_cef_plugin PRIVATE corona_html_service)
set_target_properties(corona_cef_plugin PROPERTIES PREFIX ""
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugin/$<CONFIG>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugin/$<CONFIG>"
    INSTALL_RPATH "$ORIGIN/../..")
if(UNIX AND NOT APPLE)
    set_property(TARGET corona_cef_plugin APPEND PROPERTY BUILD_RPATH "$ORIGIN/../..")
endif()

if(WIN32)
    corona_install_cef_runtime(corona_cef_plugin)
else()
    # The macOS app bundle and Linux loader currently use the executable layout.
    set_property(TARGET corona_cef_plugin PROPERTY CORONA_DEPLOY_HOST corona_install_cef_runtime)
endif()

option(CORONA_EDITOR_PACKAGE_KEEP_ALL_LOCALES "Keep all CEF locales in the editor package" OFF)
set_property(TARGET corona_cef_plugin APPEND PROPERTY CORONA_PACKAGE_OPTIONS CORONA_EDITOR_PACKAGE_KEEP_ALL_LOCALES)
