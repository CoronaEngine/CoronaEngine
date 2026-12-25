add_executable(corona_sdk_reflection_tests
    test_registration.cpp
    ${PROJECT_SOURCE_DIR}/src/host/host_dynamic.cpp
)
target_include_directories(corona_sdk_reflection_tests
    PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
)
target_link_libraries(corona_sdk_reflection_tests
    PRIVATE corona::sdk_full
            corona::reflection
)
if(COMMAND corona_resource_copy_runtime_dlls)
    corona_resource_copy_runtime_dlls(corona_sdk_reflection_tests)
endif()
horizon_install_runtime_deps(corona_sdk_reflection_tests)
corona_tests_use_local_temp()
set(_corona_reflection_model "${PROJECT_SOURCE_DIR}/CoronaEditor/assets/wolf/fbx/Wolf.fbx")
if(EXISTS "${_corona_reflection_model}")
    add_test(NAME SdkReflectionTests COMMAND corona_sdk_reflection_tests "${_corona_reflection_model}")
else()
    add_test(NAME SdkReflectionTests COMMAND corona_sdk_reflection_tests)
endif()
