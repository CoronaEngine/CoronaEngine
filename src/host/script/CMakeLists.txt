# ==============================================================================
# Script plugin (external module over the C plugin ABI)
# ==============================================================================

# nanobind is provided by third_party/nanobind through corona_third_party.cmake.
if(NOT TARGET nanobind-static)
    nanobind_build_library(nanobind-static)
endif()

add_library(CoronaPythonRuntimeCoordinator STATIC
    python/python_runtime_coordinator.cpp
    python/python_runtime_coordinator.h
)
add_library(corona::python::runtime ALIAS CoronaPythonRuntimeCoordinator)
target_include_directories(CoronaPythonRuntimeCoordinator PUBLIC
    ${PROJECT_SOURCE_DIR}/src
)
target_compile_features(CoronaPythonRuntimeCoordinator PUBLIC cxx_std_20)
target_link_libraries(CoronaPythonRuntimeCoordinator PUBLIC nlohmann_json::nlohmann_json)

# The core contains the plugin internals and is also the static library the
# Python unit tests link. It intentionally links no engine C++ target.
add_library(corona_python_plugin_core STATIC
    plugin_runtime.cpp
    plugin_runtime.h
    plugin_paths.cpp
    plugin_paths.h
    plugin_logging.h
    script_system.cpp
    script_system.h
    python/host_support_bindings.cpp
    python/dynamic_bindings.cpp
    python/dynamic_bindings.h
    python/python_api.cpp
    python/python_api.h
    python/engine_scripts.h
    python/python_lifecycle.h
    python/python_path_config.cpp
    python/python_path_config.h
    python/python_error_handler.cpp
    python/python_error_handler.h
    python/python_value.h
    python/python_runtime_coordinator.h
    python/corona_engine_module.cpp
)
# Embed the binding factory so the standalone plugin needs no companion Python file.
set(_factory "${CMAKE_CURRENT_SOURCE_DIR}/python/reflection_bindings.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_factory}")
file(READ "${_factory}" _factory_source)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/reflection_bindings.inc"
    CONTENT "R\"python(${_factory_source})python\"")
target_include_directories(corona_python_plugin_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_include_directories(corona_python_plugin_core PUBLIC
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/src
    ${Python_INCLUDE_DIRS}
)
target_link_libraries(corona_python_plugin_core PUBLIC
    Python::Python
    nanobind-static
    nlohmann_json::nlohmann_json
    corona::python::runtime
)
target_compile_features(corona_python_plugin_core PUBLIC cxx_std_20)

add_library(corona_python_plugin MODULE
    plugin_entry.cpp
)
target_include_directories(corona_python_plugin PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/src
    ${Python_INCLUDE_DIRS}
)
target_link_libraries(corona_python_plugin PRIVATE
    $<LINK_LIBRARY:WHOLE_ARCHIVE,corona_python_plugin_core>
)
target_compile_features(corona_python_plugin PRIVATE cxx_std_20)
set_target_properties(corona_python_plugin PROPERTIES
    PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugin"
    CORONA_DEPLOYS_PYTHON_RUNTIME TRUE
)

# Collect Python DLLs/PDBs and deploy python-runtime beside the plugin module.
# The plugin owns its runtime; the host only copies this directory during
# packaging/build deployment.
corona_configure_runtime_deps(corona_python_plugin)
corona_install_runtime_deps(corona_python_plugin)

if(BUILD_CORONA_EXAMPLES)
    # The host deploys this whole directory at startup. Keep the build-tree
    # copy fresh whenever the plugin relinks, otherwise an incremental build
    # can leave an older plugin/runtime pair beside corona_engine.
    add_custom_command(TARGET corona_python_plugin POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory
                "$<TARGET_FILE_DIR:corona_engine>/plugins/python"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory
                "$<TARGET_FILE_DIR:corona_python_plugin>"
                "$<TARGET_FILE_DIR:corona_engine>/plugins/python"
        COMMENT "[Corona:Python] Syncing plugin runtime beside corona_engine"
        VERBATIM)
endif()
