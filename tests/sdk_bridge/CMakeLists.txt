add_executable(corona_sdk_bridge_dispatch_tests
    test_bridge_dispatch.cpp
)
target_include_directories(corona_sdk_bridge_dispatch_tests
    PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
            ${PROJECT_SOURCE_DIR}/src/sdk_bridge
)
target_link_libraries(corona_sdk_bridge_dispatch_tests
    PRIVATE corona::sdk_bridge
            corona::dynamic_binding
            nlohmann_json::nlohmann_json
)
if(COMMAND corona_resource_copy_runtime_dlls)
    corona_resource_copy_runtime_dlls(corona_sdk_bridge_dispatch_tests)
endif()
corona_tests_use_local_temp()
set(_corona_bridge_model "${PROJECT_SOURCE_DIR}/CoronaEditor/assets/wolf/fbx/Wolf.fbx")
if(EXISTS "${_corona_bridge_model}")
    add_test(NAME SdkBridgeDispatchTests COMMAND corona_sdk_bridge_dispatch_tests "${_corona_bridge_model}")
else()
    add_test(NAME SdkBridgeDispatchTests COMMAND corona_sdk_bridge_dispatch_tests)
endif()
