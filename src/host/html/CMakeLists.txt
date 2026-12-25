# The HTML service drives CEF outside the scene DAG.
add_library(corona_html_service STATIC
    html_host.cpp
    html_panel_content.cpp
    html_service.cpp
    html_scheduler.cpp
    html_system.cpp
    cef/async_script_calls.cpp
    cef/cef_app.cpp
    cef/cef_client.cpp
    cef/cef_input.cpp
    cef/cef_osr_mode.cpp
    cef/cef_runtime.cpp
    cef/cef_shared_texture_probe.cpp
    cef/dynamic_bridge.cpp
    cef/popup_overlay.cpp
)
add_library(corona::html ALIAS corona_html_service)
target_compile_features(corona_html_service PUBLIC cxx_std_20)
target_include_directories(corona_html_service
    PUBLIC ${PROJECT_SOURCE_DIR}/src
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CEF_INCLUDE_DIR} ${CEF_ROOT}
)
target_link_libraries(corona_html_service PRIVATE
    corona_surface_protocol
    corona::reflection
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
