add_library(corona_test_plugin_ok MODULE fixture_plugin.cpp)
target_include_directories(corona_test_plugin_ok PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/include)
target_compile_features(corona_test_plugin_ok PRIVATE cxx_std_20)
target_link_libraries(corona_test_plugin_ok PRIVATE nlohmann_json::nlohmann_json)
set_target_properties(corona_test_plugin_ok PROPERTIES PREFIX "")

add_library(corona_test_plugin_consumer MODULE fixture_plugin.cpp)
target_include_directories(corona_test_plugin_consumer PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/include)
target_compile_features(corona_test_plugin_consumer PRIVATE cxx_std_20)
target_compile_definitions(corona_test_plugin_consumer PRIVATE CORONA_TEST_CONSUMER=1)
target_link_libraries(corona_test_plugin_consumer PRIVATE nlohmann_json::nlohmann_json)
set_target_properties(corona_test_plugin_consumer PROPERTIES PREFIX "")

add_library(corona_test_plugin_bad_abi MODULE fixture_bad_abi.cpp)
target_include_directories(corona_test_plugin_bad_abi PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_compile_features(corona_test_plugin_bad_abi PRIVATE cxx_std_20)
set_target_properties(corona_test_plugin_bad_abi PROPERTIES PREFIX "")

add_library(corona_test_plugin_legacy MODULE fixture_legacy_v7.c)
target_compile_features(corona_test_plugin_legacy PRIVATE c_std_11)
set_target_properties(corona_test_plugin_legacy PROPERTIES PREFIX "")

add_library(corona_test_plugin_no_entry MODULE fixture_no_entry.cpp)
target_include_directories(corona_test_plugin_no_entry PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_compile_features(corona_test_plugin_no_entry PRIVATE cxx_std_20)
set_target_properties(corona_test_plugin_no_entry PROPERTIES PREFIX "")

add_executable(corona_plugin_host_tests test_plugin_host.cpp)
target_include_directories(corona_plugin_host_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/src
)
target_link_libraries(corona_plugin_host_tests PRIVATE
    corona::host::plugin_host
    corona::reflection
    corona::host_services
    nlohmann_json::nlohmann_json
)
target_compile_definitions(corona_plugin_host_tests PRIVATE
    CORONA_TEST_PLUGIN_DIR="$<TARGET_FILE_DIR:corona_test_plugin_ok>"
)
add_dependencies(corona_plugin_host_tests
    corona_test_plugin_legacy
    corona_test_plugin_ok
    corona_test_plugin_consumer
    corona_test_plugin_bad_abi
    corona_test_plugin_no_entry
)
add_test(NAME PluginHostTests COMMAND corona_plugin_host_tests)
set_tests_properties(PluginHostTests PROPERTIES TIMEOUT 60)
corona_tests_use_local_temp()

if(WIN32 AND CORONA_ENABLE_PYTHON AND TARGET corona_python_plugin)
    add_executable(corona_python_plugin_loader_tests test_python_plugin_host.cpp)
    target_include_directories(corona_python_plugin_loader_tests PRIVATE
        ${PROJECT_SOURCE_DIR}/include
        ${PROJECT_SOURCE_DIR}/src
    )
    target_link_libraries(corona_python_plugin_loader_tests PRIVATE
        corona::host::plugin_host
        corona::reflection
    )
    target_compile_definitions(corona_python_plugin_loader_tests PRIVATE
        CORONA_TEST_PYTHON_PLUGIN="$<TARGET_FILE:corona_python_plugin>"
        CORONA_TEST_PYTHON_DLL_NAME="python${Python_VERSION_MAJOR}${Python_VERSION_MINOR}.dll"
        CORONA_TEST_PYTHON_ERROR_FILE="$<TARGET_FILE_DIR:corona_python_plugin_loader_tests>/python-loader-error.txt"
    )
    add_dependencies(corona_python_plugin_loader_tests corona_python_plugin)
    add_custom_command(TARGET corona_python_plugin_loader_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${PROJECT_SOURCE_DIR}/embedded_python"
            "$<TARGET_FILE_DIR:corona_python_plugin_loader_tests>/CabbageEditor"
        VERBATIM
    )
    add_test(NAME PythonPluginLoaderTests COMMAND corona_python_plugin_loader_tests)
    set_tests_properties(PythonPluginLoaderTests PROPERTIES TIMEOUT 120)
    corona_tests_use_local_temp()
endif()
