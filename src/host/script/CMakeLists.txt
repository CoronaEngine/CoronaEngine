# ==============================================================================
# Script System (with Python binding)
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

# Create system library
corona_add_system(script
    SOURCES
        python/python_lifecycle.h
        python/python_runtime_coordinator.h
        python/python_api.h
        python/engine_scripts.h
        script_host.h
        script_host.cpp
        script_system.cpp
        python/host_support_bindings.cpp
        python/dynamic_bindings.cpp
            python/python_api.cpp
        python/python_path_config.cpp
        python/python_error_handler.cpp
        python/corona_engine_module.cpp
    DEPENDENCIES
        corona::dynamic_binding
        corona::host_services
        Python::Python
        nanobind-static
        corona::resource::manager
        corona-gpu-runtime
        corona::python::runtime
        # geometry：复用 build_mesh_devices_from_scene（GPU MeshDevice 构建单一来源）。
        # geometry 不依赖 script，此依赖无环。
        corona::system::geometry
        corona::system::optics
)

target_compile_definitions(corona_script_system PRIVATE CORONA_ENABLE_PYTHON_API)

# Add Python-specific include directories
target_include_directories(corona_script_system PUBLIC
    ${Python_INCLUDE_DIRS}
)

# Add Python library directories
target_link_directories(corona_script_system PUBLIC
    ${Python_LIBRARY_DIRS}
)
