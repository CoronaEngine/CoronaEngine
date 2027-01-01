add_executable(corona_python_dynamic_binding_tests
    test_python_dynamic_binding.cpp
)
target_include_directories(corona_python_dynamic_binding_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src ${CORONA_PLUGIN_ROOT}/python/src
    ${CORONA_PLUGIN_ROOT}/python/src/python
)
target_link_libraries(corona_python_dynamic_binding_tests PRIVATE
    corona_python_plugin_core
    corona::host::plugin_host
    corona::reflection
    corona_python_embed
)
add_test(NAME PythonDynamicBindingTests COMMAND corona_python_dynamic_binding_tests)
add_executable(corona_python_lifecycle_tests
    test_python_lifecycle.cpp
)
target_include_directories(corona_python_lifecycle_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src ${CORONA_PLUGIN_ROOT}/python/src
)
add_test(NAME PythonLifecycleTests COMMAND corona_python_lifecycle_tests)

add_executable(corona_python_runtime_coordinator_tests
    test_python_runtime_coordinator.cpp
)
target_include_directories(corona_python_runtime_coordinator_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src ${CORONA_PLUGIN_ROOT}/python/src
)
target_link_libraries(corona_python_runtime_coordinator_tests PRIVATE
    corona::python::runtime
)
add_test(NAME PythonRuntimeCoordinatorTests COMMAND corona_python_runtime_coordinator_tests)

add_executable(corona_python_value_tests test_python_value.cpp)
target_include_directories(corona_python_value_tests PRIVATE
    ${CORONA_PLUGIN_ROOT}/python/src/python
)
target_link_libraries(corona_python_value_tests PRIVATE corona_python_embed nlohmann_json::nlohmann_json)
add_test(NAME PythonValueTests COMMAND corona_python_value_tests)

add_executable(corona_python_path_config_tests
    test_python_path_config.cpp
    ${CORONA_PLUGIN_ROOT}/python/src/python/python_path_config.cpp
    ${CORONA_PLUGIN_ROOT}/python/src/plugin_runtime.cpp
    ${CORONA_PLUGIN_ROOT}/python/src/plugin_paths.cpp
)
target_include_directories(corona_python_path_config_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/src/abi
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src ${CORONA_PLUGIN_ROOT}/python/src
)
target_link_libraries(corona_python_path_config_tests PRIVATE corona_python_paths nlohmann_json::nlohmann_json)
add_test(NAME PythonPathConfigTests COMMAND corona_python_path_config_tests)

# 夹具写在 TEMP 时会被本机策略拒绝，统一指到构建目录。
corona_tests_use_local_temp()
