# ==============================================================================
# Script System (with Python binding)
# ==============================================================================

find_package(nanobind CONFIG REQUIRED)

# Build nanobind static library (required for Python binding).
if(NOT TARGET nanobind-static)
    nanobind_build_library(nanobind-static)
endif()

add_library(CoronaPythonRuntimeCoordinator STATIC
    python/python_runtime_coordinator.cpp
    ${PROJECT_SOURCE_DIR}/include/corona/systems/script/python_runtime_coordinator.h
)
add_library(corona::python::runtime ALIAS CoronaPythonRuntimeCoordinator)
target_include_directories(CoronaPythonRuntimeCoordinator PUBLIC
    ${PROJECT_SOURCE_DIR}/include
)
target_compile_features(CoronaPythonRuntimeCoordinator PUBLIC cxx_std_20)
target_link_libraries(CoronaPythonRuntimeCoordinator PUBLIC nlohmann_json::nlohmann_json)

# Create system library
corona_add_system(script
    SOURCES
        ${PROJECT_SOURCE_DIR}/include/corona/systems/script/python_lifecycle.h
        ${PROJECT_SOURCE_DIR}/include/corona/systems/script/python_runtime_coordinator.h
        script_system.cpp
        ${PROJECT_SOURCE_DIR}/src/engine/engine_runtime_api.cpp
        ${PROJECT_SOURCE_DIR}/src/systems/optics/vision_settings.cpp
        python/host_support_bindings.cpp
            python/python_api.cpp
        python/python_path_config.cpp
        python/python_error_handler.cpp
    DEPENDENCIES
        Python::Python
        nanobind-static
        corona::resource::manager
        Horizon
        SDL3::SDL3-static
        corona::python::runtime
        # geometry：复用 build_mesh_devices_from_scene（GPU MeshDevice 构建单一来源）。
        # geometry 不依赖 script，此依赖无环。
        corona::system::geometry
)

# Add Python-specific include directories
target_include_directories(corona_script_system PUBLIC
    ${Python_INCLUDE_DIRS}
)

target_include_directories(corona_script_system PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# Add Python library directories
target_link_directories(corona_script_system PUBLIC
    ${Python_LIBRARY_DIRS}
)
