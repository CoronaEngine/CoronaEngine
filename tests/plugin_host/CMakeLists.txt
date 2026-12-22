add_library(corona_test_plugin_ok MODULE fixture_plugin.cpp)
target_include_directories(corona_test_plugin_ok PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_compile_features(corona_test_plugin_ok PRIVATE cxx_std_20)
target_link_libraries(corona_test_plugin_ok PRIVATE nlohmann_json::nlohmann_json)
set_target_properties(corona_test_plugin_ok PROPERTIES PREFIX "")

add_library(corona_test_plugin_bad_abi MODULE fixture_bad_abi.cpp)
target_include_directories(corona_test_plugin_bad_abi PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_compile_features(corona_test_plugin_bad_abi PRIVATE cxx_std_20)
set_target_properties(corona_test_plugin_bad_abi PROPERTIES PREFIX "")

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
    corona::dynamic_binding
    corona::host_services
    nlohmann_json::nlohmann_json
)
target_compile_definitions(corona_plugin_host_tests PRIVATE
    CORONA_TEST_PLUGIN_DIR="$<TARGET_FILE_DIR:corona_test_plugin_ok>"
)
add_dependencies(corona_plugin_host_tests
    corona_test_plugin_ok
    corona_test_plugin_bad_abi
    corona_test_plugin_no_entry
)
add_test(NAME PluginHostTests COMMAND corona_plugin_host_tests)
set_tests_properties(PluginHostTests PROPERTIES TIMEOUT 60)
corona_tests_use_local_temp()
