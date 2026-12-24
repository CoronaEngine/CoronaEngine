add_executable(corona_sdk_bridge_dispatch_tests
    test_bridge_dispatch.cpp
    ${PROJECT_SOURCE_DIR}/src/host/host_dynamic.cpp
)
target_include_directories(corona_sdk_bridge_dispatch_tests
    PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
            ${PROJECT_SOURCE_DIR}/src/host/scene_bridge
)
target_link_libraries(corona_sdk_bridge_dispatch_tests
    PRIVATE corona::scene_bridge
            corona::reflection
            nlohmann_json::nlohmann_json
)
if(COMMAND corona_resource_copy_runtime_dlls)
    corona_resource_copy_runtime_dlls(corona_sdk_bridge_dispatch_tests)
endif()
horizon_install_runtime_deps(corona_sdk_bridge_dispatch_tests)
corona_tests_use_local_temp()
set(_corona_bridge_model "${PROJECT_SOURCE_DIR}/CoronaEditor/assets/wolf/fbx/Wolf.fbx")
if(EXISTS "${_corona_bridge_model}")
    add_test(NAME SdkBridgeDispatchTests COMMAND corona_sdk_bridge_dispatch_tests "${_corona_bridge_model}")
else()
    add_test(NAME SdkBridgeDispatchTests COMMAND corona_sdk_bridge_dispatch_tests)
endif()
if(NOT CORONA_SDK_SHARED)
    add_executable(corona_sdk_bridge_json_tests
        test_sdk_json.cpp
        ${PROJECT_SOURCE_DIR}/src/host/scene_bridge/sdk_json.cpp
    )
    target_include_directories(corona_sdk_bridge_json_tests
        PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
                ${PROJECT_SOURCE_DIR}/src/host/scene_bridge
    )
    target_link_libraries(corona_sdk_bridge_json_tests
        PRIVATE corona::sdk
                pfr::pfr
                nlohmann_json::nlohmann_json
    )
    corona_tests_use_local_temp()
    add_test(NAME SdkBridgeJsonTests COMMAND corona_sdk_bridge_json_tests)
endif()
