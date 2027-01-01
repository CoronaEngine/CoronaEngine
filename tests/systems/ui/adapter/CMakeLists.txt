# The C++ engine integration is only used by standalone browser tests.
get_target_property(_sdk corona_html_service CORONA_CEF_ROOT)
add_library(corona_html_adapter STATIC EXCLUDE_FROM_ALL
    html/html_system.cpp
    html/standalone.cpp
)
target_compile_features(corona_html_adapter PUBLIC cxx_std_20)
target_include_directories(corona_html_adapter PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/src
    ${CORONA_PLUGIN_ROOT}/cef/html ${_sdk}/include ${_sdk})
target_link_libraries(corona_html_adapter PUBLIC corona_html_service
    PRIVATE corona_window_protocol Horizon::logging)
add_library(corona::html ALIAS corona_html_adapter)
