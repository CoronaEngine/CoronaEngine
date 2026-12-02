# ==============================================================================
# corona_cef.cmake
#
# CEF is provided by the Conan package cef-binary. CMake only consumes the
# unpacked CEF root and builds libcef_dll_wrapper from that package.
#
# CEF deployment has exactly one implementation: corona_install_cef_runtime().
# Targets reached through corona_add_example() and directly configured targets
# such as examples/engine used to deploy CEF through two different code paths
# with two different file sets, so the engine and the examples disagreed about
# locales and about CEF's own vulkan-1.dll. The function is declared before the
# "CEF disabled" early return, so callers never have to test whether it exists.
# ==============================================================================

include_guard(GLOBAL)

option(CORONA_ENABLE_CEF "Enable CEF integration for CoronaEngine" ON)

set(CEF_AVAILABLE OFF)

# ------------------------------------------------------------------------------
# Deploy the CEF payload next to an executable
#
# An executable that calls CefInitialize needs the payload beside it: CefSettings
# points resources_dir_path and locales_dir_path at the executable's directory,
# and libcef.dll resolves from there. The Conan package keeps the binaries per
# configuration and the resources in Resources/, so both parts are copied here
# instead of relying on whoever runs the build to do it by hand.
#
# vulkan-1.dll is deliberately not taken from CEF: the engine already deploys the
# Vulkan loader it was built against (see horizon_install_vulkan_runtime), and
# replacing it with CEF's copy would change that.
# ------------------------------------------------------------------------------
function(corona_install_cef_runtime target_name)
    if(NOT TARGET ${target_name})
        message(FATAL_ERROR "corona_install_cef_runtime: target '${target_name}' does not exist")
    endif()
    if(NOT CORONA_ENABLE_CEF OR NOT CEF_AVAILABLE)
        return()
    endif()
    if(NOT DEFINED CEF_ROOT OR CEF_ROOT STREQUAL "")
        message(FATAL_ERROR
            "[Corona:CEF] CEF runtime copy requires CEF_ROOT from the Conan cef-binary package.")
    endif()
    if(NOT IS_DIRECTORY "${CEF_RES_DIR}")
        message(FATAL_ERROR "[Corona:CEF] CEF resources not found: ${CEF_RES_DIR}")
    endif()

    # Debug uses the CEF Debug binaries; Release, RelWithDebInfo and MinSizeRel use
    # the Release runtime, matching how the Conan package ships them.
    set(_cef_config_root "$<IF:$<CONFIG:Debug>,${CEF_ROOT}/Debug,${CEF_ROOT}/Release>")
    set(_cef_files
        "${_cef_config_root}/libcef.dll"
        "${_cef_config_root}/chrome_elf.dll"
        "${_cef_config_root}/d3dcompiler_47.dll"
        "${_cef_config_root}/dxcompiler.dll"
        "${_cef_config_root}/dxil.dll"
        "${_cef_config_root}/libEGL.dll"
        "${_cef_config_root}/libGLESv2.dll"
        "${_cef_config_root}/v8_context_snapshot.bin"
        "${_cef_config_root}/vk_swiftshader.dll"
        "${_cef_config_root}/vk_swiftshader_icd.json")

    # CEF expects locales/, .pak and .dat files next to the exe. The distribution
    # ships ~220 locale packs (~48 MB) while the engine pins a single locale
    # (settings.locale = "zh-CN" in src/systems/ui/cef/cef_client.cpp), so copy the
    # resource files without locales/ and then only the packs that can actually be
    # selected. en-US is kept because it is CEF's own documented fallback locale.
    file(GLOB _cef_resource_entries "${CEF_RES_DIR}/*")
    set(_cef_resources_kept)
    foreach(_cef_entry IN LISTS _cef_resource_entries)
        get_filename_component(_cef_entry_name "${_cef_entry}" NAME)
        if(NOT _cef_entry_name STREQUAL "locales")
            list(APPEND _cef_resources_kept "${_cef_entry}")
        endif()
    endforeach()

    set(_cef_kept_locales zh-CN en-US)
    set(_cef_locale_paks)
    foreach(_cef_locale IN LISTS _cef_kept_locales)
        if(EXISTS "${CEF_RES_DIR}/locales/${_cef_locale}.pak")
            list(APPEND _cef_locale_paks "${CEF_RES_DIR}/locales/${_cef_locale}.pak")
        else()
            message(WARNING "[Corona:CEF] Locale pack missing: ${_cef_locale}.pak")
        endif()
    endforeach()

    add_custom_command(
        TARGET ${target_name}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
            "$<TARGET_FILE_DIR:${target_name}>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${_cef_files}
            "$<TARGET_FILE_DIR:${target_name}>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${_cef_resources_kept}
            "$<TARGET_FILE_DIR:${target_name}>"
        COMMAND ${CMAKE_COMMAND} -E make_directory
            "$<TARGET_FILE_DIR:${target_name}>/locales"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${_cef_locale_paks}
            "$<TARGET_FILE_DIR:${target_name}>/locales"
        COMMENT "[Corona:CEF] Deploy CEF runtime -> ${target_name}"
        VERBATIM)
endfunction()

if(CORONA_ENABLE_CEF)
    # Sources gate their CEF includes on `#if CORONA_ENABLE_CEF`. Define it in both
    # cases so the disabled build is a compile-time constant rather than an
    # undefined macro, and so nothing can silently include CEF by accident.
    add_compile_definitions(CORONA_ENABLE_CEF=1)
else()
    add_compile_definitions(CORONA_ENABLE_CEF=0)
    message(STATUS "CEF: disabled")
    return()
endif()

# Resolve the package from the CMakeDeps config that `conan install` rewrites on
# every configure. Do not add a CORONA_CEF_ROOT cache variable as a second source:
# Conan writes toolchain variables with `set(... CACHE STRING ...)` and no FORCE, so
# a cached path survives a rebuilt CEF package and the build silently keeps using
# the previous package folder. Override with the standard `cef-binary_DIR` instead.
find_package(cef-binary CONFIG REQUIRED)
if(NOT DEFINED cef-binary_INCLUDE_DIR OR cef-binary_INCLUDE_DIR STREQUAL "")
    message(FATAL_ERROR
        "CEF is enabled but the cef-binary package did not expose cef-binary_INCLUDE_DIR. "
        "Run 'python build_tools/dev.py configure' so the "
        "Conan dependency is installed.")
endif()

get_filename_component(CEF_ROOT "${cef-binary_INCLUDE_DIR}" ABSOLUTE)
get_filename_component(CEF_ROOT "${CEF_ROOT}" DIRECTORY)
set(CEF_INCLUDE_DIR "${CEF_ROOT}/include")
set(CEF_RES_DIR "${CEF_ROOT}/Resources")

if(NOT EXISTS "${CEF_INCLUDE_DIR}/cef_base.h")
    message(FATAL_ERROR "CEF headers not found: expected ${CEF_INCLUDE_DIR}/cef_base.h")
endif()

if(NOT EXISTS "${CEF_ROOT}/CMakeLists.txt")
    message(FATAL_ERROR "CEF CMakeLists.txt not found: expected ${CEF_ROOT}/CMakeLists.txt")
endif()

set(CEF_AVAILABLE ON)
message(STATUS "CEF: using Conan package root ${CEF_ROOT}")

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
    list(APPEND CEF_LINK_LIBRARIES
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
