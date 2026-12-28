add_test(NAME VisionReSTIRGIReservoirTests
    COMMAND ${Python_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_restir_gi_native_math.py)
set_tests_properties(VisionReSTIRGIReservoirTests PROPERTIES LABELS "cpu;vision;restir" SKIP_RETURN_CODE 77 TIMEOUT 60)

add_test(NAME VisionReSTIRSharedReblurTests
    COMMAND ${Python_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_shared_plane_reblur.py)
set_tests_properties(VisionReSTIRSharedReblurTests PROPERTIES LABELS "cpu;vision;restir" SKIP_RETURN_CODE 77 TIMEOUT 60)

add_executable(corona_vision_render_mode_config_tests
    test_vision_render_mode_config.cpp
)
target_include_directories(corona_vision_render_mode_config_tests
    PRIVATE
        ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
        ${PROJECT_SOURCE_DIR}/src/systems/optics
        ${CMAKE_SOURCE_DIR}/src/vision
)
target_link_libraries(corona_vision_render_mode_config_tests
    PRIVATE
        corona::system::optics
        vision-all_libs
)
add_test(NAME VisionRenderModeConfigTests
         COMMAND corona_vision_render_mode_config_tests)
set_tests_properties(VisionRenderModeConfigTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>")

add_executable(corona_lightfield_geometry_tests
    test_lightfield_geometry.cpp
)
target_include_directories(corona_lightfield_geometry_tests
    PRIVATE ${CMAKE_SOURCE_DIR}/src/vision
)
target_link_libraries(corona_lightfield_geometry_tests
    PRIVATE vision-all_libs
)
add_test(NAME LightFieldGeometryTests
         COMMAND corona_lightfield_geometry_tests)
set_tests_properties(LightFieldGeometryTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>")

add_executable(corona_vision_material_adapter_tests
    test_vision_material_adapter.cpp
)
target_include_directories(corona_vision_material_adapter_tests
    PRIVATE
        ${PROJECT_SOURCE_DIR}/src/systems/optics
        ${CMAKE_SOURCE_DIR}/src/vision
)
target_link_libraries(corona_vision_material_adapter_tests
    PRIVATE
        corona::system::optics
        vision-all_libs
)
add_test(NAME VisionMaterialAdapterTests COMMAND corona_vision_material_adapter_tests)
set_tests_properties(VisionMaterialAdapterTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>"
)

add_executable(corona_vision_pipeline_key_tests
    test_vision_pipeline_key.cpp
)
target_include_directories(corona_vision_pipeline_key_tests
    PRIVATE
        ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
)
target_link_libraries(corona_vision_pipeline_key_tests
    PRIVATE
        corona::system::optics
)
add_test(NAME VisionPipelineKeyTests
         COMMAND corona_vision_pipeline_key_tests)
set_tests_properties(VisionPipelineKeyTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>")

add_executable(corona_vision_scene_resource_tests
    test_vision_scene_resource.cpp
)
target_include_directories(corona_vision_scene_resource_tests
    PRIVATE
        ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
)
target_link_libraries(corona_vision_scene_resource_tests
    PRIVATE
        corona::system::optics
)
add_test(NAME VisionSceneResourceTests
         COMMAND corona_vision_scene_resource_tests)
set_tests_properties(VisionSceneResourceTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>")

add_executable(corona_vision_interop_lifetime_tests
    test_vision_interop_lifetime.cpp
)
target_include_directories(corona_vision_interop_lifetime_tests
    PRIVATE
        ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
        ${PROJECT_SOURCE_DIR}/src/systems/optics
)
target_link_libraries(corona_vision_interop_lifetime_tests
    PRIVATE
        corona::system::optics
)
add_test(NAME VisionInteropLifetimeTests
         COMMAND corona_vision_interop_lifetime_tests)
set_tests_properties(VisionInteropLifetimeTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>")

add_executable(corona_vision_device_lifetime_tests test_vision_device_lifetime.cpp)
target_include_directories(corona_vision_device_lifetime_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/src/vision)
target_link_libraries(corona_vision_device_lifetime_tests PRIVATE
    corona::engine vision-all_libs)
add_test(NAME VisionDeviceLifetimeTests COMMAND corona_vision_device_lifetime_tests)
set_tests_properties(VisionDeviceLifetimeTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>"
    LABELS "cpu;vision;lifetime" TIMEOUT 30)

add_executable(corona_vision_geometry_gpu_resource_tests
    test_vision_geometry_gpu_resource.cpp
)
target_include_directories(corona_vision_geometry_gpu_resource_tests
    PRIVATE
        ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
        ${PROJECT_SOURCE_DIR}/src/systems/optics
        ${CMAKE_SOURCE_DIR}/src/vision
)
target_link_libraries(corona_vision_geometry_gpu_resource_tests
    PRIVATE
        corona::system::optics
        vision-all_libs
)
add_test(NAME VisionGeometryGpuResourceTests
         COMMAND corona_vision_geometry_gpu_resource_tests)
add_test(NAME VisionSoftwareGridTests
         COMMAND corona_vision_geometry_gpu_resource_tests --trace-updates)
set_tests_properties(VisionSoftwareGridTests PROPERTIES
    ENVIRONMENT "OC_SOFTWARE_TRACE=1;OC_SOFTWARE_BACKEND=clipmap;OC_SDF_RESOLUTION=128"
    SKIP_REGULAR_EXPRESSION "SKIP:" RUN_SERIAL TRUE)
add_test(NAME VisionWorldBoundsGpuTests
         COMMAND corona_vision_geometry_gpu_resource_tests --world-bounds-gpu)
set_tests_properties(VisionGeometryGpuResourceTests VisionSoftwareGridTests VisionWorldBoundsGpuTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>")

add_executable(corona_optics_storage_snapshot_tests
    test_storage_snapshot.cpp
)
target_link_libraries(corona_optics_storage_snapshot_tests PRIVATE corona::engine)
add_test(NAME OpticsStorageSnapshotTests
         COMMAND corona_optics_storage_snapshot_tests)

add_executable(corona_diagnostic_env_tests
    test_diagnostic_env.cpp
)
target_include_directories(corona_diagnostic_env_tests
    PRIVATE
        ${PROJECT_SOURCE_DIR}/src/systems/optics
        ${PROJECT_SOURCE_DIR}/src/systems/optics/..
)
add_test(NAME DiagnosticEnvTests
         COMMAND corona_diagnostic_env_tests)

corona_use_vision_test_runtime(
    corona_vision_material_adapter_tests
    corona_vision_geometry_gpu_resource_tests
    corona_vision_device_lifetime_tests
)
