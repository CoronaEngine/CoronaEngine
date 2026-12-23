
# ==============================================================================
# Vision sub-project (integrated into CoronaEngine)
#
# This file is meant to be included via `add_subdirectory(vision)` from the
# CoronaEngine src directory as a required renderer module. It does not issue its own
# `project()` call or override global output directories. Third-party
# dependencies (glfw, Horizon) are resolved at the root level
# through third-party targets (see build_tools/cmake/corona_third_party.cmake) and reused here.
# ==============================================================================

# Vision sources require C++20 and use Vulkan compute.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED True)

# Vision links static libraries (vision-window-base, the ReBLUR kernels) into its
# shared modules. Position-independent code is required for that on ELF targets and
# MSVC neither needs it nor complains, so the omission only showed up when the Linux
# link failed with "recompile with -fPIC".
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

add_compile_definitions(_SILENCE_STDEXT_ARR_ITERS_DEPRECATION_WARNING)

# ------------------------------------------------------------------------------
# Output directory layout (scoped to the Vision subtree only)
#
# Vision's per-target CMakeLists reference `${CMAKE_RUNTIME_OUTPUT_DIRECTORY}`
# and `${CMAKE_LIBRARY_OUTPUT_DIRECTORY}` directly, e.g.
#     set_target_properties(<tgt> PROPERTIES
#         LIBRARY_OUTPUT_DIRECTORY ${CMAKE_LIBRARY_OUTPUT_DIRECTORY}
#         RUNTIME_OUTPUT_DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY})
# If those variables are empty (CoronaEngine does not set them globally), CMake
# collapses the argument list and parses the property name `LIBRARY_OUTPUT_DIRECTORY`
# as if its value were the literal string `RUNTIME_OUTPUT_DIRECTORY`. That produces
# DLLs under `build/vision/.../RUNTIME_OUTPUT_DIRECTORY/<Config>/...`, while
# Vision test executables (hardcoded to `${CMAKE_BINARY_DIR}/bin/`) cannot find them at runtime.
#
# Force the same `build/bin` / `build/lib` layout used by the standalone Vision
# project. Because `set()` here is plain (no PARENT_SCOPE / CACHE), the override is
# confined to the Vision subtree and leaves CoronaEngine's other targets alone.
# ------------------------------------------------------------------------------
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

# Bridge the legacy Vision test option to the CoronaEngine-controlled option.
set(OCARINA_BUILD_TESTS ${VISION_BUILD_TESTS} CACHE INTERNAL "Vision test toggle (alias of VISION_BUILD_TESTS)")

# Preserve module-relative includes such as base/... and render_core/....
include_directories(${CMAKE_CURRENT_SOURCE_DIR})

if (MSVC)
    add_compile_options(/wd4996)
    add_compile_options(/MP)
endif ()

message(STATUS "[Vision] Integrating Vulkan compute renderer")
message(STATUS "[Vision] VISION_BUILD_TESTS = ${VISION_BUILD_TESTS}")

function(vision_add_plugin name)
    cmake_parse_arguments(PLUGIN "" "CATEGORY" "SOURCES;DEPENDENCE" ${ARGN})
    set(lib_name vision-${PLUGIN_CATEGORY}-${name})

    add_library(${lib_name} MODULE ${PLUGIN_SOURCES})
    set_property(GLOBAL APPEND PROPERTY CORONA_VISION_PLUGIN_TARGETS ${lib_name})
    target_link_libraries(${lib_name} PRIVATE
            vision-base
            vision-math
            ${PLUGIN_DEPENDENCE})

    target_compile_definitions(${lib_name} PRIVATE
            VISION_PLUGIN_NAME="${name}"
            VISION_CATEGORY="${PLUGIN_CATEGORY}")
    set(category vision-${PLUGIN_CATEGORY})
    add_dependencies(${category} ${lib_name})

    set_target_properties(${lib_name} PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY ${CMAKE_LIBRARY_OUTPUT_DIRECTORY}
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}
#            WINDOWS_EXPORT_ALL_SYMBOLS ON
            UNITY_BUILD OFF
            DEBUG_POSTFIX "")

    # Only modules with runtime constructors participate in hot reload. An empty
    # patch registry cannot be applied by Horizon's transactional runtime.
    foreach(source IN LISTS PLUGIN_SOURCES)
        if(source MATCHES "[.]cpp$")
            file(READ "${source}" source_text)
            if(source_text MATCHES "VS_(REGISTER_HOTFIX|MAKE_CLASS_CREATOR_HOTFIX)")
                corona_add_hotfix_patch("${lib_name}")
                break()
            endif()
        endif()
    endforeach()
endfunction()

function(vision_add_builtin_nodes)
    cmake_parse_arguments(ARG "" "TARGET;CATEGORY;HOST;REGISTRY" "SOURCES;DEPENDENCE" ${ARGN})
    if(ARG_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "Unknown arguments to vision_add_builtin_nodes: ${ARG_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT ARG_TARGET OR NOT ARG_CATEGORY OR NOT ARG_HOST OR NOT ARG_SOURCES OR NOT ARG_REGISTRY)
        message(FATAL_ERROR "vision_add_builtin_nodes requires TARGET, CATEGORY, HOST, SOURCES and REGISTRY")
    endif()

    add_library(${ARG_TARGET} OBJECT ${ARG_SOURCES} ${ARG_REGISTRY})
    set_target_properties(${ARG_TARGET} PROPERTIES UNITY_BUILD OFF)
    target_compile_definitions(${ARG_TARGET} PRIVATE VISION_CATEGORY="${ARG_CATEGORY}")
    target_link_libraries(${ARG_TARGET} PRIVATE
            corona-gpu-runtime
            Horizon::ocarina-include
            vision-window
            vision-UI
            vision-ext
            vision-math
            ${ARG_DEPENDENCE})

    target_link_libraries(${ARG_HOST} PRIVATE ${ARG_TARGET})

    # The registry source must not be compiled into the patch module: the
    # original process owns the builtin registry, while the patch only exposes
    # its hotfix constructors.
    corona_add_hotfix_patch(${ARG_TARGET}
            SOURCES ${ARG_SOURCES}
            LINK_LIBRARIES ${ARG_HOST} vision-math ${ARG_DEPENDENCE})
endfunction()

# Horizon (ocarina) is resolved at the CoronaEngine root level
# (see build_tools/cmake/corona_third_party.cmake). Do not re-declare here.

add_subdirectory(ext)
add_subdirectory(window)
add_subdirectory(UI)
#add_subdirectory(hotfix)
option(CORONA_PAPER_RENDERING "Enable Mob-FGSR and Hillaire rendering, GPU demo and tests" OFF)
if(CORONA_PAPER_RENDERING)
    add_subdirectory(paper_rendering)
    # The optional geometry shader argument must match in Vision plugins and hosts.
    target_compile_definitions(corona-gpu-runtime INTERFACE CORONA_PAPER_RENDERING=1)
endif()
add_subdirectory(base)
if(CORONA_PAPER_RENDERING)
    target_link_libraries(vision-base PRIVATE corona-paper-rendering)
    if(TARGET corona_optics_system)
        target_link_libraries(corona_optics_system PRIVATE corona-paper-rendering)
    endif()
endif()
add_subdirectory(math)
add_subdirectory(pipelines)
add_subdirectory(render_core)

if (VISION_BUILD_TESTS)
    add_subdirectory(tests)
endif ()


add_library(vision-main INTERFACE)
target_link_libraries(vision-main INTERFACE
        vision-base
        vision-window
        vision-pipeline
        vision-math)

add_library(vision-all_libs INTERFACE)
target_link_libraries(vision-all_libs INTERFACE
        vision-main
        vision-plugins)
