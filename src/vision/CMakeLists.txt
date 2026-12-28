
# ==============================================================================
# Vision sub-project (integrated into CoronaEngine)
#
# This file is meant to be included via `add_subdirectory(vision)` from the
# CoronaEngine src directory as a required renderer module. It does not issue its own
# `project()` call or override global output directories. Third-party
# dependencies (Horizon) are resolved at the root level
# through third-party targets (see build_tools/cmake/corona_third_party.cmake) and reused here.
# ==============================================================================

# Vision sources require C++20 and use Vulkan compute.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED True)

# Vision links static libraries (including the ReBLUR kernels) into its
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
# DLLs under `build/vision/.../RUNTIME_OUTPUT_DIRECTORY/<Config>/...`,
# outside the renderer runtime directory.
#
# Force the same `build/bin` / `build/lib` layout used by the standalone Vision
# project. Because `set()` here is plain (no PARENT_SCOPE / CACHE), the override is
# confined to the Vision subtree and leaves CoronaEngine's other targets alone.
# ------------------------------------------------------------------------------
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

# Preserve module-relative includes such as base/... and render_core/....
include_directories(${CMAKE_CURRENT_SOURCE_DIR})

if(CORONA_ENABLE_COHERENT_RASTER)
    enable_language(CUDA)
    add_subdirectory(coherent_raster)
endif()

if (MSVC)
    add_compile_options(/wd4996)
    add_compile_options(/MP)
endif ()

message(STATUS "[Vision] Integrating Vulkan compute renderer")

function(vision_add_plugin name)
    cmake_parse_arguments(PLUGIN "" "CATEGORY" "SOURCES;DEPENDENCE" ${ARGN})
    set(lib_name vision-${PLUGIN_CATEGORY}-${name})

    add_library(${lib_name} MODULE ${PLUGIN_SOURCES})
    set_property(GLOBAL APPEND PROPERTY CORONA_VISION_PLUGIN_TARGETS ${lib_name})
    target_link_libraries(${lib_name} PRIVATE
            vision-base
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
            nlohmann_json::nlohmann_json
            ${ARG_DEPENDENCE})

    target_link_libraries(${ARG_HOST} PRIVATE ${ARG_TARGET})
endfunction()

# Horizon (ocarina) is resolved at the CoronaEngine root level
# (see build_tools/cmake/corona_third_party.cmake). Do not re-declare here.

add_subdirectory(paper_rendering)
add_subdirectory(base)
target_link_libraries(vision-base PRIVATE corona-paper-rendering)
if(TARGET corona_optics_system)
    target_link_libraries(corona_optics_system PRIVATE corona-paper-rendering)
endif()
add_subdirectory(pipelines)
add_subdirectory(render_core)

# Offline developer tool. Keep it out of the engine and its runtime package.
add_executable(vision-precompute EXCLUDE_FROM_ALL precompute.cpp)
target_link_libraries(vision-precompute PRIVATE vision-base)
add_dependencies(vision-precompute vision-material-principled_bsdf vision-sampler-independent vision-spectrum-srgb)
horizon_install_runtime_deps(vision-precompute)
corona_copy_target_runtime_dlls(vision-precompute)

add_library(vision-main INTERFACE)
target_link_libraries(vision-main INTERFACE
        vision-base
        vision-pipeline)

add_library(vision-all_libs INTERFACE)
target_link_libraries(vision-all_libs INTERFACE
        vision-main
        vision-plugins)

if(CORONA_ENABLE_COHERENT_RASTER)
    coherent_raster_add_app(corona_coherent_vision EXCLUDE_FROM_ALL coherent_raster/app/vision.cpp)
    target_compile_definitions(corona_coherent_vision PRIVATE CR_VISION_DRIVER=1)
    target_link_libraries(corona_coherent_vision PRIVATE vision-all_libs)
    add_dependencies(corona_coherent_vision corona-gpu-runtime vision-integrator-coherent_raster)
    set_target_properties(corona_coherent_vision PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:corona-gpu-runtime>")
    horizon_install_vulkan_runtime(corona_coherent_vision)
endif()
