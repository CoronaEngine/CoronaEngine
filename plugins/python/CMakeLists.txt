# ==============================================================================
# Script plugin (external module over the C plugin ABI)
# ==============================================================================

set(CORONA_EMBEDDED_PYTHON_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/scripts")
include(embedding.cmake)
include(requirements.cmake)

set(NB_CREATE_INSTALL_RULES OFF CACHE BOOL "" FORCE)
set(NB_USE_SUBMODULE_DEPS ON CACHE BOOL "" FORCE)
set(NB_TEST OFF CACHE BOOL "" FORCE)
add_subdirectory("${CORONA_THIRD_PARTY_DIR}/nanobind"
    "${CMAKE_BINARY_DIR}/third_party/nanobind" EXCLUDE_FROM_ALL)

if(NOT TARGET nanobind-static)
    nanobind_build_library(nanobind-static)
endif()

add_library(CoronaPythonRuntimeCoordinator STATIC
    src/python/python_runtime_coordinator.cpp
    src/python/python_runtime_coordinator.h
)
add_library(corona::python::runtime ALIAS CoronaPythonRuntimeCoordinator)
target_include_directories(CoronaPythonRuntimeCoordinator PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/src/concurrency
)
target_compile_features(CoronaPythonRuntimeCoordinator PUBLIC cxx_std_20)
target_link_libraries(CoronaPythonRuntimeCoordinator PUBLIC nlohmann_json::nlohmann_json)

# The core contains the plugin internals and is also the static library the
# Python unit tests link. It intentionally links no engine C++ target.
add_library(corona_python_plugin_core STATIC
    src/plugin_runtime.cpp
    src/plugin_runtime.h
    src/plugin_paths.cpp
    src/plugin_paths.h
    src/plugin_logging.h
    src/script_system.cpp
    src/script_system.h
    src/python/host_support_bindings.cpp
    src/python/dynamic_bindings.cpp
    src/python/dynamic_bindings.h
    src/python/python_api.cpp
    src/python/python_api.h
    src/python/engine_scripts.h
    src/python/python_lifecycle.h
    src/python/python_path_config.cpp
    src/python/python_path_config.h
    src/python/python_error_handler.cpp
    src/python/python_error_handler.h
    src/python/python_value.h
    src/python/python_runtime_coordinator.h
    src/python/corona_engine_module.cpp
)
# Embed the binding factory so the standalone plugin needs no companion Python file.
set(_factory "${CMAKE_CURRENT_SOURCE_DIR}/src/python/reflection_bindings.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_factory}")
file(READ "${_factory}" _factory_source)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/reflection_bindings.inc"
    CONTENT "R\"python(${_factory_source})python\"")
target_include_directories(corona_python_plugin_core PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}"
    ${PROJECT_SOURCE_DIR}/src/abi
)
target_include_directories(corona_python_plugin_core PUBLIC
    ${PROJECT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(corona_python_plugin_core PUBLIC
    corona_python_embed
    nanobind-static
    nlohmann_json::nlohmann_json
    corona::python::runtime
)
target_link_libraries(corona_python_plugin_core PRIVATE corona_python_paths)
target_compile_features(corona_python_plugin_core PUBLIC cxx_std_20)

add_library(corona_python_plugin MODULE
    src/plugin_entry.cpp
)
target_link_libraries(corona_python_plugin PRIVATE
    $<LINK_LIBRARY:WHOLE_ARCHIVE,corona_python_plugin_core>
)
target_compile_features(corona_python_plugin PRIVATE cxx_std_20)
set_target_properties(corona_python_plugin PROPERTIES
    CORONA_PYTHON_SCRIPTS "${CORONA_EMBEDDED_PYTHON_SOURCE_DIR}"
    PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugin"
)

# Collect Python DLLs/PDBs and deploy python-runtime beside the plugin module.
# Packaging collects the module directory as a unit.
include(runtime.cmake)
corona_deploy_python_runtime(corona_python_plugin)

option(CORONA_EDITOR_PACKAGE_PYTHON_BRIDGE "Include corona_python_bridge.dll in the editor package when one is found" ON)
set_property(TARGET corona_python_plugin APPEND PROPERTY CORONA_PACKAGE_OPTIONS CORONA_EDITOR_PACKAGE_PYTHON_BRIDGE)

if(BUILD_CORONA_EDITOR)
    if(NOT EXISTS "${CORONA_EMBEDDED_PYTHON_SOURCE_DIR}/main.py")
        message(FATAL_ERROR "[Python] Missing embedded editor scripts: ${CORONA_EMBEDDED_PYTHON_SOURCE_DIR}")
    endif()
    set(_editor "${CMAKE_CURRENT_BINARY_DIR}/editor-tools")
    configure_file("${CORONA_BUILD_TOOLS_DIR}/export_game.py" "${_editor}/player_export.py" COPYONLY)
    configure_file(plugin.json "${_editor}/legacy-player.json" COPYONLY)
    set_property(TARGET corona_python_plugin PROPERTY CORONA_EDITOR_SOURCES
        "${CORONA_EMBEDDED_PYTHON_SOURCE_DIR}" "${_editor}")
endif()
