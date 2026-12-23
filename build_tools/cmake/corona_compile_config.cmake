# ==============================================================================
# corona_compile_config.cmake
#
# Purpose:
# Centralize compiler settings and shared compile-time definitions.
#
# Highlights:
# - Maintain consistent definitions across modules.
# - Reduce scattering of preprocessor macros and toolchain tweaks.
# - Employ generator expressions (`$<...>`) for compiler/config-specific
# adjustments.
# ==============================================================================

include_guard(GLOBAL)

# Platform labels shared by installers, CPack and export_game.py. Keep the
# archive suffix and the manifest platform separate: Windows archives use
# "win64" while runtime manifests use "windows-x64".
if(WIN32)
    set(CORONA_PACKAGE_PLATFORM "windows-x64")
    set(CORONA_PACKAGE_SUFFIX "win64")
elseif(APPLE)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64|ARM64)$")
        set(CORONA_PACKAGE_PLATFORM "macos-arm64")
    else()
        set(CORONA_PACKAGE_PLATFORM "macos-x64")
    endif()
    set(CORONA_PACKAGE_SUFFIX "${CORONA_PACKAGE_PLATFORM}")
elseif(UNIX)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
        set(CORONA_PACKAGE_PLATFORM "linux-x64")
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
        set(CORONA_PACKAGE_PLATFORM "linux-arm64")
    else()
        set(CORONA_PACKAGE_PLATFORM "linux-${CMAKE_SYSTEM_PROCESSOR}")
    endif()
    set(CORONA_PACKAGE_SUFFIX "${CORONA_PACKAGE_PLATFORM}")
else()
    message(FATAL_ERROR "Unsupported package platform: ${CMAKE_SYSTEM_NAME}")
endif()

# ELF shared objects must be position independent. Static archives that are
# embedded in libcorona_sdk.so are normally built without PIC, so opt the whole
# tree in whenever the self-contained shared SDK product is requested.
if(CORONA_SDK_SHARED AND UNIX)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON CACHE BOOL
        "Required for the shared Corona SDK package on ELF platforms" FORCE)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ------------------------------------------------------------------------------
# Helper: render a CMake path as a C string literal body
#
# `corona_c_string_path(INPUT out_var)`
#
# CMake always stores paths with forward slashes, but a literal handed to Win32
# through std::filesystem is expected in native form, so Windows also gets the
# separator conversion. POSIX keeps its forward slashes and only needs escaping;
# converting them would produce paths like "\usr\local" that no runtime accepts.
# ------------------------------------------------------------------------------
function(corona_c_string_path INPUT OUT_VAR)
    set(_val "${INPUT}")

    if(WIN32)
        string(REPLACE "/" "\\" _val "${_val}")
    endif()

    # Escape for a C string literal: backslashes first, then quotes.
    string(REPLACE "\\" "\\\\" _val "${_val}")
    string(REPLACE "\"" "\\\"" _val "${_val}")

    set(${OUT_VAR} "${_val}" PARENT_SCOPE)
endfunction()

# ------------------------------------------------------------------------------
# Python path macro definitions
#
# CPython's on-disk layout is platform-specific; corona_python_layout owns the
# definition (and corona_runtime_deps uses the same one for deployment, so the
# two cannot drift). The version comes from the interpreter find_package(Python)
# already resolved.
# ------------------------------------------------------------------------------
include("${CMAKE_CURRENT_LIST_DIR}/corona_python_layout.cmake")

set(_CORONA_PY_VERSION "${Python_VERSION_MAJOR}.${Python_VERSION_MINOR}")
corona_python_layout(_CORONA_PY_HOME _CORONA_PY_STDLIB_REL _CORONA_PY_EXT_MODULES_REL)

corona_c_string_path("${_CORONA_PY_HOME}" _CORONA_PY_HOME_ESC)
corona_c_string_path("${_CORONA_PY_VERSION}" _CORONA_PY_VERSION_ESC)

# ------------------------------------------------------------------------------
# Global compile definitions
# ------------------------------------------------------------------------------
add_compile_definitions(
    $<$<CXX_COMPILER_ID:MSVC>:_CRT_SECURE_NO_WARNINGS>

    NOMINMAX

    ENTT_ID_TYPE=uint64_t

    ENTT_USE_ATOMIC

    CORONA_PYTHON_HOME_DIR=\"${_CORONA_PY_HOME_ESC}\"
    $<$<PLATFORM_ID:Windows>:CORONA_PYTHON_STDLIB_REL=\"${_CORONA_PY_STDLIB_REL}\">
    $<$<PLATFORM_ID:Windows>:CORONA_PYTHON_EXT_MODULES_REL=\"${_CORONA_PY_EXT_MODULES_REL}\">
    CORONA_PYTHON_VERSION=\"${_CORONA_PY_VERSION_ESC}\"
)

if(CORONA_BUILD_HARDWARE)
    add_compile_definitions(CORONA_ENABLE_HARDWARE)
endif()

# ------------------------------------------------------------------------------
# MSVC runtime strategy
# ------------------------------------------------------------------------------
if(MSVC OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    set(CMAKE_MSVC_RUNTIME_LIBRARY
        $<$<CONFIG:Debug>:MultiThreadedDebugDLL>$<$<NOT:$<CONFIG:Debug>>:MultiThreadedDLL>
    )
endif()

# ------------------------------------------------------------------------------
# Unified UTF-8 policy
#
# This file is included before Horizon is added, so the workspace source tree
# and all CoronaEngine subdirectories inherit the same policy. Horizon's legacy
# long-form charset options are normalized in corona_third_party.cmake.
#
# We deliberately use the shortcut /utf-8 (== /source-charset:utf-8 +
# /execution-charset:utf-8) because OpenUSD also injects /utf-8 on every pxr
# target. Mixing /utf-8 with the long form triggers MSVC D8016.
#
# Apply UTF-8 to host C/C++ compilation.
# ------------------------------------------------------------------------------
if(MSVC OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    add_compile_options(
        $<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>
    )
endif()

# ------------------------------------------------------------------------------
# Summary
# ------------------------------------------------------------------------------
message(STATUS "[Compile] MSVC runtime=${CMAKE_MSVC_RUNTIME_LIBRARY}")
message(STATUS "[Compile] Charset=UTF-8 via /utf-8 (C/CXX only, downstream of this file)")
