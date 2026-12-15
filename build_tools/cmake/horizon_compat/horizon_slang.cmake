include_guard(GLOBAL)

# Slang is distributed by upstream as a prebuilt SDK archive. The dependency
# bootstrap extracts it into .workspace/cache/dependencies/slang/<version>/<asset>.
if(WIN32)
    if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|arm64|aarch64")
        set(_corona_slang_asset "windows-aarch64")
    else()
        set(_corona_slang_asset "windows-x86_64")
    endif()
elseif(APPLE)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|ARM64|aarch64")
        set(_corona_slang_asset "macos-aarch64")
    else()
        set(_corona_slang_asset "macos-x86_64")
    endif()
else()
    set(_corona_slang_asset "linux-x86_64-glibc-2.28")
endif()

set(_corona_slang_root
    "${CORONA_DEPENDENCY_CACHE_DIR}/slang/2026.11/${_corona_slang_asset}")
if(NOT EXISTS "${_corona_slang_root}/include/slang.h")
    message(FATAL_ERROR
        "[3rdparty] Slang SDK is missing at ${_corona_slang_root}. "
        "Run 'python build_tools/dev.py install' to fetch pinned binary dependencies.")
endif()

set(corona_slang_ROOT "${_corona_slang_root}")
set(HORIZON_SLANG_VERSION "2026.11" CACHE STRING "Slang binary distribution version")
set(HORIZON_SLANG_RUNTIME_FILES)
if(WIN32)
    file(GLOB _corona_slang_dlls CONFIGURE_DEPENDS "${_corona_slang_root}/bin/*.dll")
    list(APPEND HORIZON_SLANG_RUNTIME_FILES ${_corona_slang_dlls})
    list(REMOVE_DUPLICATES HORIZON_SLANG_RUNTIME_FILES)
    if(NOT HORIZON_SLANG_RUNTIME_FILES)
        message(FATAL_ERROR "[3rdparty] Slang runtime DLLs were not found in ${_corona_slang_root}/bin")
    endif()
endif()
set_property(GLOBAL PROPERTY HORIZON_SLANG_RUNTIME_FILES "${HORIZON_SLANG_RUNTIME_FILES}")

function(_corona_slang_component name library)
    if(TARGET slang::${name})
        return()
    endif()
    add_library(slang::${name} SHARED IMPORTED GLOBAL)
    set_target_properties(slang::${name} PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${_corona_slang_root}/include")
    if(NOT name STREQUAL "slang-rt")
        set_property(TARGET slang::${name} PROPERTY INTERFACE_LINK_LIBRARIES slang::slang)
    endif()
    if(WIN32)
        set_target_properties(slang::${name} PROPERTIES
            IMPORTED_IMPLIB "${_corona_slang_root}/lib/${library}.lib"
            IMPORTED_LOCATION "${_corona_slang_root}/bin/${library}.dll")
    elseif(APPLE)
        set_target_properties(slang::${name} PROPERTIES
            IMPORTED_LOCATION "${_corona_slang_root}/lib/lib${library}.dylib")
    else()
        set_target_properties(slang::${name} PROPERTIES
            IMPORTED_LOCATION "${_corona_slang_root}/lib/lib${library}.so")
    endif()
endfunction()

if(NOT TARGET slang::slang)
    add_library(slang::slang SHARED IMPORTED GLOBAL)
    set_target_properties(slang::slang PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${_corona_slang_root}/include"
        INTERFACE_COMPILE_DEFINITIONS "SLANG_DYNAMIC")
    if(WIN32)
        set_target_properties(slang::slang PROPERTIES
            IMPORTED_IMPLIB "${_corona_slang_root}/lib/slang.lib"
            IMPORTED_LOCATION "${_corona_slang_root}/bin/slang.dll")
    elseif(APPLE)
        set_target_properties(slang::slang PROPERTIES
            IMPORTED_LOCATION "${_corona_slang_root}/lib/libslang.dylib")
    else()
        set_target_properties(slang::slang PROPERTIES
            IMPORTED_LOCATION "${_corona_slang_root}/lib/libslang.so")
    endif()
endif()
_corona_slang_component(slang-rt slang-rt)
_corona_slang_component(gfx gfx)
_corona_slang_component(slang-compiler slang-compiler)
target_compile_definitions(slang::gfx INTERFACE SLANG_GFX_DYNAMIC)

_horizon_alias_target(horizon::slang slang::slang)
_horizon_alias_target(horizon::slang_rt slang::slang-rt)
_horizon_alias_target(horizon::gfx slang::gfx)

unset(_corona_slang_asset)
unset(_corona_slang_root)
unset(_corona_slang_dlls)
