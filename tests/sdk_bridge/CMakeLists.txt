add_executable(corona_sdk_bridge_json_tests
    test_sdk_json.cpp
    ${PROJECT_SOURCE_DIR}/src/sdk_bridge/sdk_json.cpp
)
target_include_directories(corona_sdk_bridge_json_tests
    PRIVATE ${PROJECT_SOURCE_DIR}/include
            ${PROJECT_SOURCE_DIR}/src/sdk_bridge
)
target_link_libraries(corona_sdk_bridge_json_tests
    PRIVATE corona::sdk
            nlohmann_json::nlohmann_json
)
corona_tests_use_local_temp()
add_test(NAME SdkBridgeJsonTests COMMAND corona_sdk_bridge_json_tests)
