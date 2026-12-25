# ==============================================================================
# corona_cef.cmake
#
# CEF's pinned binary distribution is prepared in .workspace/cache/dependencies.
# CMake only consumes the unpacked CEF root and builds libcef_dll_wrapper.
#
# CEF deployment has exactly one implementation: corona_install_cef_runtime().
# Targets reached through corona_add_host_program() and directly configured targets
# used to deploy CEF through two different code paths with two different file sets,
# so the engine and its hosts disagreed about locales and about CEF's own
# vulkan-1.dll. The function is declared before the
# "CEF disabled" early return, so callers never have to test whether it exists.
# ==============================================================================

include_guard(GLOBAL)

option(CORONA_ENABLE_CEF "Build the CEF-backed HTML service" ON)
# Keep existing headless presets working when only CORONA_ENABLE_CEF is set.
# Set -DCORONA_ENABLE_UI=ON/OFF explicitly to build either module on its own.
if(NOT DEFINED CORONA_ENABLE_UI)
    set(CORONA_ENABLE_UI "${CORONA_ENABLE_CEF}")
endif()

set(CEF_AVAILABLE OFF)

# ------------------------------------------------------------------------------
# Deploy the CEF payload next to an executable
#
# An executable that calls CefInitialize needs the payload beside it: CefSettings
# points resources_dir_path and locales_dir_path at the executable's directory,
# and libcef.dll resolves from there. The pinned SDK keeps the binaries per
# configuration and the resources in Resources/, so both parts are copied here
# instead of relying on whoever runs the build to do it by hand.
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
    if(NOT CORONA_ENABLE_CEF OR NOT CEF_AVAILABLE)
        return()
    endif()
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
            -P "${CORONA_BUILD_TOOLS_DIR}/cmake/corona_deploy_cef.cmake"
        COMMENT "[Corona:CEF] Deploy CEF runtime -> ${target_name}"
        VERBATIM)
endfunction()

if(NOT CORONA_ENABLE_CEF)
    message(STATUS "CEF: disabled")
    return()
endif()

if(WIN32)
    set(_corona_cef_asset windows64)
elseif(APPLE)
    set(_corona_cef_asset macosarm64)
else()
    set(_corona_cef_asset linux64)
endif()
set(CEF_ROOT "${PROJECT_SOURCE_DIR}/.workspace/cache/dependencies/cef-binary/143.0.14.gdd46a37.chromium143.0.7499.193/${_corona_cef_asset}")
unset(_corona_cef_asset)
if(NOT EXISTS "${CEF_ROOT}/include/cef_base.h")
    message(FATAL_ERROR
        "[Corona:CEF] CEF headers not found under ${CEF_ROOT}. "
        "Run 'python build_tools/dev.py install' to fetch pinned binary dependencies.")
endif()
set(CEF_INCLUDE_DIR "${CEF_ROOT}/include")
set(CEF_RES_DIR "${CEF_ROOT}/Resources")

if(NOT EXISTS "${CEF_INCLUDE_DIR}/cef_base.h")
    message(FATAL_ERROR "CEF headers not found: expected ${CEF_INCLUDE_DIR}/cef_base.h")
endif()

set(CEF_AVAILABLE ON)
message(STATUS "CEF: using pinned SDK root ${CEF_ROOT}")

# CEF's cef_variables.cmake appends 'd' for Debug automatically:
# /MD -> /MDd for Debug, /MD for non-Debug configs.
set(CEF_RUNTIME_LIBRARY_FLAG "/MD" CACHE STRING "Use dynamic CRT (/MD) for CEF wrapper" FORCE)
add_subdirectory("${CEF_ROOT}" "${CMAKE_BINARY_DIR}/cef_wrapper" EXCLUDE_FROM_ALL)

if(CMAKE_CONFIGURATION_TYPES)
    set(CEF_CFG_DIR "$<CONFIG>")
else()
    set(CEF_CFG_DIR "${CMAKE_BUILD_TYPE}")
    if(CEF_CFG_DIR STREQUAL "")
        set(CEF_CFG_DIR "Release")
    endif()
endif()

set(CEF_BIN_DIR "${CEF_ROOT}/${CEF_CFG_DIR}")

# How CEF is linked is platform specific:
#   Windows  an import library beside libcef.dll           (Debug/Release/libcef.lib)
#   Linux    the shared library itself                     (Debug/Release/libcef.so)
#   macOS    a framework, loaded at runtime by cef_library_loader; there is no
#            library to link, only the system frameworks CEF's own build declares
# Consumers link CEF_LINK_LIBRARIES instead of naming files, so the platform
# logic stays here instead of being repeated in every target that embeds CEF.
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

if(WIN32)
    set(CEF_SANDBOX_LIB "${CEF_BIN_DIR}/cef_sandbox.lib")
else()
    # POSIX uses the chrome-sandbox helper executable instead of a link-time lib.
    set(CEF_SANDBOX_LIB "")
endif()
