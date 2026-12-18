# ==============================================================================
# corona_add_host_program.cmake
#
# Purpose:
#   Shared setup for a runnable host program: the windowed example and the
#   consumer smoke programs that live with the tests. It creates the executable,
#   applies the C++20 policy, and deploys the runtime files the engine needs next
#   to it.
#
# Usage:
#   corona_add_host_program(NAME <target> SOURCES <files...> [NO_EDITOR] [COPY_ASSETS])
#
#   NO_EDITOR    skip the editor frontend payload; pure SDK/consumer programs do
#                not need it and should not drag the Vite build in.
#   COPY_ASSETS  copy the shared editor assets next to the executable.
#
# Behavior:
#   - add_executable(<target> ...)
#   - target_compile_features(<target> PRIVATE cxx_std_20)
#   - Visual Studio debugger working directory = the target's output directory
#   - install Helicon / engine runtime dependencies and the assimp/FFmpeg DLLs
#   - install the editor payload unless NO_EDITOR is given
#   - optionally copy the shared assets directory
# ==============================================================================

include_guard(GLOBAL)
include(CMakeParseArguments)

# Copy the shared editor assets next to a host executable.
function(corona_copy_assets_next_to target_name)
    add_custom_command(
        TARGET ${target_name}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E echo "[${target_name}] Copy assets to $<TARGET_FILE_DIR:${target_name}>/assets"
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:${target_name}>/assets
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CORONA_EDITOR_SOURCE_DIR}/assets" $<TARGET_FILE_DIR:${target_name}>/assets
        VERBATIM
    )
endfunction()

function(corona_add_host_program)
    set(options NO_EDITOR COPY_ASSETS)
    set(oneValueArgs NAME)
    set(multiValueArgs SOURCES)
    cmake_parse_arguments(HOST "${options}" "${oneValueArgs}" "${multiValueArgs}" ${ARGN})

    if(NOT HOST_NAME)
        message(FATAL_ERROR "corona_add_host_program requires NAME")
    endif()

    if(NOT HOST_SOURCES)
        message(FATAL_ERROR "corona_add_host_program requires SOURCES for '${HOST_NAME}'")
    endif()

    add_executable(${HOST_NAME} ${HOST_SOURCES})

    target_compile_features(${HOST_NAME} PRIVATE cxx_std_20)

    # VS Generator sometimes fails to expand $<TARGET_FILE_DIR> in this property,
    # so the MSBuild macro is used directly.
    set_target_properties(${HOST_NAME} PROPERTIES
        VS_DEBUGGER_WORKING_DIRECTORY $<TARGET_FILE_DIR:${HOST_NAME}>)

    if(COMMAND helicon_install_runtime_deps)
        helicon_install_runtime_deps(${HOST_NAME})
    else()
        message(STATUS "[Corona:Host:${HOST_NAME}] helicon_install_runtime_deps not available; skipping Helicon runtime dependencies")
    endif()

    corona_install_runtime_deps(${HOST_NAME})
    corona_copy_runtime_files(corona-gpu-runtime ${HOST_NAME})
    corona_copy_runtime_files(assimp::assimp ${HOST_NAME})

    # FFmpeg runtime DLLs are UNKNOWN IMPORTED targets reached through a private
    # link chain, which corona_copy_runtime_files cannot resolve;
    # corona_resource_copy_runtime_dlls uses $<TARGET_RUNTIME_DLLS> instead.
    if(CORONA_RESOURCE_HAVE_FFMPEG AND COMMAND corona_resource_copy_runtime_dlls)
        corona_resource_copy_runtime_dlls(${HOST_NAME})
    endif()

    # The editor frontend payload belongs to hosts that embed the editor; pure
    # SDK/consumer programs opt out with NO_EDITOR.
    if(BUILD_CORONA_EDITOR AND NOT HOST_NO_EDITOR)
        corona_install_corona_editor(${HOST_NAME} CoronaEngine)
    endif()

    if(HOST_COPY_ASSETS)
        corona_copy_assets_next_to(${HOST_NAME})
    endif()

    message(STATUS "[Corona:Host] ${HOST_NAME} configured")
endfunction()
