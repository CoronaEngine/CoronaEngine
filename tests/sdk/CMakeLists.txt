add_executable(corona_sdk_types_tests test_types.cpp)
target_link_libraries(corona_sdk_types_tests PRIVATE corona::sdk)
add_test(NAME SdkTypesTests COMMAND corona_sdk_types_tests)

# Instantiating the runtime pulls the FFmpeg-backed parsers transitively; without their DLLs the
# process blocks on the Windows loader dialog instead of failing, which looks like a hang.
add_executable(corona_sdk_engine_tests test_engine.cpp)
target_link_libraries(corona_sdk_engine_tests PRIVATE corona::sdk CoronaEngine)
corona_resource_copy_runtime_dlls(corona_sdk_engine_tests)
add_test(NAME SdkEngineTests COMMAND corona_sdk_engine_tests)
set_tests_properties(SdkEngineTests PROPERTIES TIMEOUT 120)

add_executable(corona_sdk_scene_tests test_scene.cpp)
target_link_libraries(corona_sdk_scene_tests PRIVATE corona::sdk CoronaEngine)
corona_resource_copy_runtime_dlls(corona_sdk_scene_tests)
add_test(NAME SdkSceneTests COMMAND corona_sdk_scene_tests)
set_tests_properties(SdkSceneTests PROPERTIES TIMEOUT 180)

add_executable(corona_sdk_camera_tests test_camera.cpp)
target_link_libraries(corona_sdk_camera_tests PRIVATE corona::sdk CoronaEngine)
corona_resource_copy_runtime_dlls(corona_sdk_camera_tests)
add_test(NAME SdkCameraTests COMMAND corona_sdk_camera_tests)
set_tests_properties(SdkCameraTests PROPERTIES TIMEOUT 180)

add_executable(corona_sdk_material_tests test_material.cpp)
target_link_libraries(corona_sdk_material_tests PRIVATE corona::sdk CoronaEngine)
corona_resource_copy_runtime_dlls(corona_sdk_material_tests)
add_test(NAME SdkMaterialTests COMMAND corona_sdk_material_tests)
set_tests_properties(SdkMaterialTests PROPERTIES TIMEOUT 180)
