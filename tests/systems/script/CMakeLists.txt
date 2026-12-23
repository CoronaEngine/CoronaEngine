add_executable(corona_python_dynamic_binding_tests
    test_python_dynamic_binding.cpp
    ${PROJECT_SOURCE_DIR}/src/host/host_dynamic.cpp
)
target_include_directories(corona_python_dynamic_binding_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/src/host/script/python
)
target_link_libraries(corona_python_dynamic_binding_tests PRIVATE
    corona_python_plugin_core
    corona::host::plugin_host
    corona::reflection
    Python::Python
)
add_test(NAME PythonDynamicBindingTests COMMAND corona_python_dynamic_binding_tests)
add_executable(corona_python_lifecycle_tests
    test_python_lifecycle.cpp
)
target_include_directories(corona_python_lifecycle_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
)
add_test(NAME PythonLifecycleTests COMMAND corona_python_lifecycle_tests)

add_executable(corona_python_runtime_coordinator_tests
    test_python_runtime_coordinator.cpp
)
target_include_directories(corona_python_runtime_coordinator_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
)
target_link_libraries(corona_python_runtime_coordinator_tests PRIVATE
    corona::python::runtime
)
add_test(NAME PythonRuntimeCoordinatorTests COMMAND corona_python_runtime_coordinator_tests)

add_executable(corona_python_value_tests test_python_value.cpp)
target_include_directories(corona_python_value_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/src/host/script/python
)
target_link_libraries(corona_python_value_tests PRIVATE Python::Python nlohmann_json::nlohmann_json)
add_test(NAME PythonValueTests COMMAND corona_python_value_tests)

add_executable(corona_python_path_config_tests
    test_python_path_config.cpp
    ${PROJECT_SOURCE_DIR}/src/host/script/python/python_path_config.cpp
    ${PROJECT_SOURCE_DIR}/src/host/script/plugin_runtime.cpp
    ${PROJECT_SOURCE_DIR}/src/host/script/plugin_paths.cpp
)
target_include_directories(corona_python_path_config_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
)
target_link_libraries(corona_python_path_config_tests PRIVATE nlohmann_json::nlohmann_json)
add_test(NAME PythonPathConfigTests COMMAND corona_python_path_config_tests)

# These fixtures initialize CPython directly. Unlike the packaged hosts
# they don't deploy a private stdlib. Resolve it from the matching interpreter
# rather than from the current working directory or an unrelated system Python.
include(corona_python_layout)
corona_python_layout(_test_python_home _test_stdlib _test_ext)
if(EXISTS "${_test_python_home}/${_test_stdlib}/encodings/__init__.py")
    set_tests_properties(PythonDynamicBindingTests PythonValueTests PROPERTIES
        ENVIRONMENT "PYTHONHOME=${_test_python_home}")
endif()

# 夹具写在 TEMP 时会被本机策略拒绝，统一指到构建目录。
corona_tests_use_local_temp()
