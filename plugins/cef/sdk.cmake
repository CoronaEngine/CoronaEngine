# Plugin-owned CEF SDK and platform deployment rules.
include_guard(GLOBAL)

# ------------------------------------------------------------------------------
# Deploy CEF beside the module on Windows or beside the platform host.
# Standalone tests may also pass an executable as the deployment target.
#
# Windows engine hosts deploy their own loader (horizon_install_vulkan_runtime).
# Standalone HTML hosts need the CEF loader for ANGLE/SwiftShader software OSR.
# On Linux, libcef and its bundled ANGLE instead expect CEF's libvulkan.so.1
# beside libcef.so, so corona_deploy_cef.cmake includes that file with the rest
# of the Linux CEF runtime.
# ------------------------------------------------------------------------------
function(corona_install_cef_runtime target_name)
    cmake_parse_arguments(CEF_DEPLOY "STANDALONE" "" "" ${ARGN})
    if(NOT TARGET ${target_name})
        message(FATAL_ERROR "corona_install_cef_runtime: target '${target_name}' does not exist")
    endif()
    get_target_property(CEF_ROOT corona_html_service CORONA_CEF_ROOT)
    set(CEF_RES_DIR "${CEF_ROOT}/Resources")
    if(NOT DEFINED CEF_ROOT OR CEF_ROOT STREQUAL "")
        message(FATAL_ERROR
            "[Corona:CEF] CEF runtime copy requires CEF_ROOT from the pinned binary SDK.")
    endif()
    if(WIN32 AND NOT IS_DIRECTORY "${CEF_RES_DIR}")
        message(FATAL_ERROR "[Corona:CEF] CEF resources not found: ${CEF_RES_DIR}")
    endif()

    # Debug uses the CEF Debug binaries; Release, RelWithDebInfo and MinSizeRel use
    # the Release runtime, matching how the pinned SDK ships them. The payload
    # differs per host -- DLLs on Windows, the framework bundle on macOS, the
    # shared library plus resource files on Linux -- so the copy lives in a script
    # that receives the configuration and the destination directory.
    add_custom_command(
        TARGET ${target_name}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            "-DCEF_ROOT=${CEF_ROOT}"
            "-DCEF_CONFIG=$<CONFIG>"
            "-DCEF_STANDALONE=${CEF_DEPLOY_STANDALONE}"
            "-DDEST=$<TARGET_FILE_DIR:${target_name}>"
            "-DCEF_EXE=$<TARGET_FILE:${target_name}>"
            "-DAPP_NAME=${target_name}"
            -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/corona_deploy_cef.cmake"
        COMMENT "[Corona:CEF] Deploy CEF runtime -> ${target_name}"
        VERBATIM)
endfunction()

corona_plugin_sdk_root(CEF_ROOT)
if(NOT EXISTS "${CEF_ROOT}/include/cef_base.h")
    message(FATAL_ERROR
        "[Corona:CEF] CEF headers not found under ${CEF_ROOT}. "
        "Run 'python build_tools/dev.py install' to fetch pinned binary dependencies.")
endif()
set(CEF_INCLUDE_DIR "${CEF_ROOT}/include")
message(STATUS "CEF: using pinned SDK root ${CEF_ROOT}")

# CEF's cef_variables.cmake appends 'd' for Debug automatically:
# /MD -> /MDd for Debug, /MD for non-Debug configs.
set(CEF_RUNTIME_LIBRARY_FLAG "/MD" CACHE STRING "Use dynamic CRT (/MD) for CEF wrapper" FORCE)
add_subdirectory("${CEF_ROOT}" "${CMAKE_BINARY_DIR}/cef_wrapper" EXCLUDE_FROM_ALL)

set(CEF_LIBCEF_DEBUG "")
set(CEF_LIBCEF_RELEASE "")
set(CEF_LINK_LIBRARIES libcef_dll_wrapper)

if(APPLE)
    # The framework name contains spaces, so it cannot be a plain link item: CMake
    # splits such an item into separate arguments and the linker sees "Embedded".
    # An imported target carries the path to the framework binary intact instead.
    if(NOT TARGET cef_chromium_framework)
        add_library(cef_chromium_framework SHARED IMPORTED GLOBAL)
        set_target_properties(cef_chromium_framework PROPERTIES
            IMPORTED_LOCATION_RELEASE
                "${CEF_ROOT}/Release/Chromium Embedded Framework.framework/Chromium Embedded Framework"
            IMPORTED_LOCATION_DEBUG
                "${CEF_ROOT}/Debug/Chromium Embedded Framework.framework/Chromium Embedded Framework")
    endif()
    list(APPEND CEF_LINK_LIBRARIES
        cef_chromium_framework
        "-framework AppKit" "-framework Cocoa" "-framework IOSurface")
else()
    if(WIN32)
        set(_corona_cef_library_suffix ".lib")
    else()
        set(_corona_cef_library_suffix ".so")
    endif()
    set(CEF_LIBCEF_DEBUG "${CEF_ROOT}/Debug/libcef${_corona_cef_library_suffix}")
    set(CEF_LIBCEF_RELEASE "${CEF_ROOT}/Release/libcef${_corona_cef_library_suffix}")
    # One generator-expression item, not the debug/optimized keywords: a static
    # library records those keywords in its interface, and the consumer of a
    # multi-config generator then has to re-resolve them. A single path chosen by
    # config survives that trip, which is what the Linux link was missing.
    list(APPEND CEF_LINK_LIBRARIES
        "$<IF:$<CONFIG:Debug>,${CEF_LIBCEF_DEBUG},${CEF_LIBCEF_RELEASE}>")
    unset(_corona_cef_library_suffix)
endif()
