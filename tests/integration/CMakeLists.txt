
add_executable(corona_engine_startup_config_tests
    test_engine_startup_config.cpp
    ${PROJECT_SOURCE_DIR}/src/startup_config.cpp)
target_include_directories(corona_engine_startup_config_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(corona_engine_startup_config_tests PRIVATE nlohmann_json::nlohmann_json)
add_test(NAME EngineStartupConfigTests
    COMMAND corona_engine_startup_config_tests ${CMAKE_CURRENT_BINARY_DIR}/startup-config-fixture)
# Inspect the actual target graph while it is available during configuration.
include("${CMAKE_CURRENT_SOURCE_DIR}/test_vision_required.cmake")
add_subdirectory(shader_hotfix)
add_test(NAME PortableHotfixRuntimeTests
    COMMAND ${CMAKE_COMMAND}
        "-DREPO_ROOT=${PROJECT_SOURCE_DIR}"
        "-DTEST_DIRECTORY=${PROJECT_BINARY_DIR}/portable-hotfix-ctest/$<CONFIG>"
        "-DBUILD_ENVIRONMENT=${CORONA_DEV_BUILD_ENVIRONMENT}"
        "-DHorizon_DIR=${Horizon_DIR}"
        "-DTOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}"
        "-DGENERATOR=${CMAKE_GENERATOR}"
        "-DGENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}"
        "-DGENERATOR_TOOLSET=${CMAKE_GENERATOR_TOOLSET}"
        "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
        "-DCONFIGURATION=$<CONFIG>"
        "-DCTEST_COMMAND=${CMAKE_CTEST_COMMAND}"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/test_portable_hotfix.cmake)
set_tests_properties(PortableHotfixRuntimeTests PROPERTIES RUN_SERIAL TRUE TIMEOUT 300)
add_test(NAME EngineStartupConfigDeploymentTests
    COMMAND ${CMAKE_COMMAND}
        "-DREPO_ROOT=${PROJECT_SOURCE_DIR}"
        "-DTEST_DIRECTORY=${CMAKE_CURRENT_BINARY_DIR}/startup-config-deployment"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/test_startup_config_deploy.cmake)
set_tests_properties(EngineStartupConfigTests EngineStartupConfigDeploymentTests
    PROPERTIES TIMEOUT 20)

# UiSurfaceRemovalRaceTests was retired with DisplayCallbackGate (commit cb22c3aa removed its
# source) but the target kept being registered with only library sources, so it had no `main`
# and could never link. Nothing references it any more.

add_executable(corona_vision_reblur_tests test_vision_reblur.cpp)
target_include_directories(corona_vision_reblur_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/vision)
target_link_libraries(corona_vision_reblur_tests PRIVATE
    corona::resource::manager vision-all_libs vision-reblur-kernels)
add_test(NAME VisionReblurTests COMMAND corona_vision_reblur_tests)
# A cold Slang and driver cache can take over five minutes to compile
# the complete ReBLUR pipeline before the first dispatch.
set_tests_properties(VisionReblurTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>"
    RUN_SERIAL TRUE TIMEOUT 900)

if(TARGET vision-reblur-scheduler)
    add_executable(corona_vision_reblur_edsl_tests test_vision_reblur_edsl.cpp)
    target_include_directories(corona_vision_reblur_edsl_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/vision)
    target_link_libraries(corona_vision_reblur_edsl_tests PRIVATE vision-reblur-kernels)
    set_property(TARGET corona_vision_reblur_edsl_tests PROPERTY CORONA_FIXED_PLUGIN_TEST TRUE)
    add_test(NAME VisionReblurEdslTests COMMAND corona_vision_reblur_edsl_tests)
    set_tests_properties(VisionReblurEdslTests PROPERTIES
        WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>"
        RUN_SERIAL TRUE TIMEOUT 900)

    add_executable(corona_vision_reblur_replay test_vision_reblur_replay.cpp)
    target_include_directories(corona_vision_reblur_replay PRIVATE ${CMAKE_SOURCE_DIR}/src/vision)
    target_link_libraries(corona_vision_reblur_replay PRIVATE vision-reblur-kernels)
    set_property(TARGET corona_vision_reblur_replay PROPERTY CORONA_FIXED_PLUGIN_TEST TRUE)

    add_executable(corona_vision_reblur_scheduler_tests test_vision_reblur_scheduler.cpp)
    target_include_directories(corona_vision_reblur_scheduler_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/vision)
    target_link_libraries(corona_vision_reblur_scheduler_tests PRIVATE vision-reblur-scheduler nlohmann_json::nlohmann_json)
    add_test(NAME VisionReblurSchedulerTests COMMAND corona_vision_reblur_scheduler_tests
        --digest-fixture "${CMAKE_CURRENT_SOURCE_DIR}/data/reblur-scheduler-4.14.3.json")
    set_tests_properties(VisionReblurSchedulerTests PROPERTIES TIMEOUT 60)
endif()

# Ocarina owns its runtime tests in the Horizon workspace. Engine integration
# tests must not depend on the layout of Horizon's private test sources.

if(TARGET test-thin-lens)
    add_test(NAME VisionThinLensTests COMMAND test-thin-lens)
    set_tests_properties(VisionThinLensTests PROPERTIES
        WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>"
        RUN_SERIAL TRUE TIMEOUT 300)
endif()
add_executable(corona_vision_relax_scene_tests test_vision_relax_producers.cpp)
target_include_directories(corona_vision_relax_scene_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/vision)
target_link_libraries(corona_vision_relax_scene_tests PRIVATE corona::engine vision-all_libs vision-relax-filter)
add_test(NAME VisionRelaxPT COMMAND corona_vision_relax_scene_tests pt)
add_test(NAME VisionRelaxReSTIR COMMAND corona_vision_relax_scene_tests restir)
add_test(NAME VisionRelaxLifecycle COMMAND corona_vision_relax_scene_tests lifecycle)
set_tests_properties(VisionRelaxPT VisionRelaxReSTIR VisionRelaxLifecycle PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>"
    RUN_SERIAL TRUE TIMEOUT 300)

add_executable(corona_vision_relax_tests test_vision_relax.cpp test_vision_relax_passes.cpp)
target_include_directories(corona_vision_relax_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/vision)
target_link_libraries(corona_vision_relax_tests PRIVATE vision-relax-filter)
add_test(NAME VisionRelaxHelpers COMMAND corona_vision_relax_tests helpers)
add_test(NAME VisionRelaxPrepass COMMAND corona_vision_relax_tests prepass)
add_test(NAME VisionRelaxTemporal COMMAND corona_vision_relax_tests temporal)
add_test(NAME VisionRelaxHistory COMMAND corona_vision_relax_tests history)
add_test(NAME VisionRelaxAtrous COMMAND corona_vision_relax_tests atrous)
add_test(NAME VisionRelaxLayerHistory COMMAND corona_vision_relax_tests layers)
set_tests_properties(VisionRelaxHelpers VisionRelaxPrepass VisionRelaxTemporal VisionRelaxHistory VisionRelaxAtrous VisionRelaxLayerHistory PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:corona_vision_relax_tests>"
    RUN_SERIAL TRUE TIMEOUT 120)

add_executable(corona_vision_shader_binding_tests
    test_vision_shader_bindings.cpp test_vision_shader_comments.cpp)
target_link_libraries(corona_vision_shader_binding_tests PRIVATE corona-gpu-runtime Horizon::ocarina-include)
add_test(NAME VisionShaderBindingTests COMMAND corona_vision_shader_binding_tests)
set_tests_properties(VisionShaderBindingTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:corona_vision_shader_binding_tests>"
    RUN_SERIAL TRUE TIMEOUT 120)
if(WIN32)
    add_test(NAME VisionRayPipelineExitTests COMMAND corona_vision_shader_binding_tests --ray-pipeline-exit)
    set_tests_properties(VisionRayPipelineExitTests PROPERTIES
        WORKING_DIRECTORY "$<TARGET_FILE_DIR:corona_vision_shader_binding_tests>"
        ENVIRONMENT "VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation;OC_SOFTWARE_TRACE=0"
        FAIL_REGULAR_EXPRESSION "Validation Error|VUID-"
        RUN_SERIAL TRUE SKIP_RETURN_CODE 77 TIMEOUT 120)
endif()

add_executable(corona_vision_skinned_geometry_tests test_vision_skinned_geometry.cpp)
target_include_directories(corona_vision_skinned_geometry_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/src/systems/mechanics ${CMAKE_SOURCE_DIR}/src/vision
    ${PROJECT_SOURCE_DIR}/src/systems/optics)
target_link_libraries(corona_vision_skinned_geometry_tests PRIVATE corona::engine corona_mechanics_system vision-all_libs)
add_test(NAME VisionSkinnedGeometryTests COMMAND corona_vision_skinned_geometry_tests)
add_test(NAME VisionReSTIRSkinnedMotionTests COMMAND corona_vision_skinned_geometry_tests --restir-motion)
set_tests_properties(VisionReSTIRSkinnedMotionTests PROPERTIES
    ENVIRONMENT "VISION_EVAL_DEBUG_DIR=${CMAKE_CURRENT_BINARY_DIR}/restir-motion;VISION_EVAL_DEBUG_FRAME=1")
# The geometry fixture rebuilds several independent ReBLUR pipelines. On a
# cold driver a single pipeline set can take over a minute to create.
set_tests_properties(VisionSkinnedGeometryTests VisionReSTIRSkinnedMotionTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>" RUN_SERIAL TRUE TIMEOUT 900)

# The shared-display case runs the same scene checks using only the PT plugin.
# Compile the fixture once. The full scene probe also loads the RT plugins.
add_library(corona_vision_scene_checks OBJECT test_vision_engine_scene.cpp)
target_include_directories(corona_vision_scene_checks PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/src/systems/optics
    ${CMAKE_SOURCE_DIR}/src/vision)
target_link_libraries(corona_vision_scene_checks PRIVATE corona_optics_system corona_geometry_system vision-main)
add_executable(corona_vision_shared_display_tests $<TARGET_OBJECTS:corona_vision_scene_checks>
    ${PROJECT_SOURCE_DIR}/src/shared_data_hub.cpp)
target_link_libraries(corona_vision_shared_display_tests PRIVATE
    corona_optics_system corona_geometry_system corona_script_system vision-main vision-scene-plugins)
add_dependencies(corona_vision_shared_display_tests vision-integrator-pt)
set_property(TARGET corona_vision_shared_display_tests PROPERTY CORONA_FIXED_PLUGIN_TEST TRUE)
add_executable(corona_vision_engine_scene_tests $<TARGET_OBJECTS:corona_vision_scene_checks>
    ${PROJECT_SOURCE_DIR}/src/shared_data_hub.cpp)
target_link_libraries(corona_vision_engine_scene_tests PRIVATE
    corona_optics_system corona_geometry_system corona_script_system vision-all_libs)
add_dependencies(corona_vision_engine_scene_tests corona_vision_shared_display_tests)
add_test(NAME VisionEngineSceneTests COMMAND corona_vision_engine_scene_tests)
add_test(NAME VisionCameraSettingsTests COMMAND corona_vision_engine_scene_tests --cpu-only)
add_test(NAME VisionSharedDisplayTests COMMAND corona_vision_shared_display_tests --shared-display)
add_test(NAME VisionSunDirectionTests COMMAND corona_vision_engine_scene_tests --sun-direction)
add_test(NAME VisionHotfixRendererTests COMMAND corona_vision_engine_scene_tests --hotfix)
set_tests_properties(VisionHotfixRendererTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>"
    RUN_SERIAL TRUE TIMEOUT 300)
add_test(NAME VisionImportedEmissionTests COMMAND corona_vision_engine_scene_tests --imported-emission)
add_test(NAME VisionModelBaseColorTests COMMAND corona_vision_engine_scene_tests --model-base-color)
add_test(NAME VisionMaterialParametersTests COMMAND corona_vision_engine_scene_tests --material-parameters)
add_test(NAME VisionModelEmissionTextureTests COMMAND corona_vision_engine_scene_tests --model-emission-texture)
set_tests_properties(VisionCameraSettingsTests VisionSharedDisplayTests VisionSunDirectionTests VisionImportedEmissionTests VisionModelBaseColorTests VisionModelEmissionTextureTests VisionMaterialParametersTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>"
    RUN_SERIAL TRUE TIMEOUT 300)
set_tests_properties(VisionEngineSceneTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>")

add_executable(corona_vision_restir_math_tests test_vision_restir_math.cpp)
target_include_directories(corona_vision_restir_math_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/vision)
target_link_libraries(corona_vision_restir_math_tests PRIVATE vision-base vision-math)
set_property(TARGET corona_vision_restir_math_tests PROPERTY CORONA_FIXED_PLUGIN_TEST TRUE)
add_test(NAME VisionReSTIRMathTests COMMAND corona_vision_restir_math_tests)
set_tests_properties(VisionReSTIRMathTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:corona_vision_restir_math_tests>"
    RUN_SERIAL TRUE TIMEOUT 120)

add_executable(corona_vision_restir_history_tests test_vision_restir_history.cpp)
target_include_directories(corona_vision_restir_history_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/vision)
target_link_libraries(corona_vision_restir_history_tests PRIVATE corona::resource::manager vision-all_libs)
add_test(NAME VisionReSTIRHistoryTests COMMAND corona_vision_restir_history_tests)
set_tests_properties(VisionReSTIRHistoryTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>"
    RUN_SERIAL TRUE TIMEOUT 600)

add_executable(corona_vision_restir_estimator_tests
    test_vision_restir_estimators.cpp
    test_vision_restir_reservoir_lifetimes.cpp
    test_vision_restir_continuation.cpp
    test_vision_principled_stable_planes.cpp)
target_include_directories(corona_vision_restir_estimator_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src/vision)
target_link_libraries(corona_vision_restir_estimator_tests PRIVATE
    corona::resource::manager vision-all_libs vision-integrator-ReSTIR)
add_test(NAME VisionReSTIREstimatorTests COMMAND corona_vision_restir_estimator_tests)
add_test(NAME VisionReSTIRWinnerTargetTests COMMAND corona_vision_restir_estimator_tests)
set_tests_properties(VisionReSTIRWinnerTargetTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>"
    ENVIRONMENT "VISION_TEST_GI_WINNER_TARGET_ONLY=1"
    RUN_SERIAL TRUE TIMEOUT 180)
add_test(NAME VisionPrincipledStablePlanes
    COMMAND corona_vision_restir_estimator_tests --principled-stable-planes)
set_tests_properties(VisionPrincipledStablePlanes PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>"
    RUN_SERIAL TRUE TIMEOUT 300)
# Shader compilation can dominate the first run.
set_tests_properties(VisionReSTIREstimatorTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:vision-material-principled_bsdf>"
    RUN_SERIAL TRUE
    TIMEOUT 900)
add_test(NAME VisionReSTIRVisibilityMIS
    COMMAND ${Python_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/vision/tests/test_restir_visibility_mis.py)
set_tests_properties(VisionReSTIRVisibilityMIS PROPERTIES TIMEOUT 30)
add_test(NAME VisionReSTIRPairwiseMIS
    COMMAND ${Python_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/vision/tests/test_restir_pairwise_mis.py)
add_test(NAME VisionReSTIRGISupport
    COMMAND ${Python_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/vision/tests/test_restir_gi_support.py)
set_tests_properties(VisionReSTIRPairwiseMIS VisionReSTIRGISupport PROPERTIES TIMEOUT 30)




if(CORONA_ENABLE_CEF)
    # The multisurface smoke probe drives the CEF UI system's surface policy.
add_executable(corona_ui_multisurface_smoke
    ui_multisurface_smoke.cpp
    ${PROJECT_SOURCE_DIR}/src/shared_data_hub.cpp
)
target_include_directories(corona_ui_multisurface_smoke
    PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
            ${PROJECT_SOURCE_DIR}/src/systems/ui
)
target_link_libraries(corona_ui_multisurface_smoke
    PRIVATE corona_ui_system corona_display_system corona_script_system corona::resource::manager
            EnTT::EnTT nlohmann_json::nlohmann_json Vulkan::Headers
)
horizon_install_runtime_deps(corona_ui_multisurface_smoke)
add_test(NAME UiMultiSurfaceSmoke
         COMMAND corona_ui_multisurface_smoke)
add_test(NAME UiSurfaceFormatPolicyTests
         COMMAND corona_ui_multisurface_smoke --surface-format-policy)
set_tests_properties(UiSurfaceFormatPolicyTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:corona_ui_multisurface_smoke>"
    RUN_SERIAL TRUE TIMEOUT 30)
set_tests_properties(UiMultiSurfaceSmoke PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:corona_ui_multisurface_smoke>"
    RUN_SERIAL TRUE
    SKIP_RETURN_CODE 77
    TIMEOUT 180
)
endif()

# Keep the Vulkan loader next to every probe executable. Windows searches the
# executable directory before system directories, regardless of CTest's PATH.
get_property(_integration_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_target IN LISTS _integration_targets)
    get_target_property(_type ${_target} TYPE)
    if(_type STREQUAL "EXECUTABLE")
        horizon_install_vulkan_runtime(${_target})
    endif()
endforeach()

corona_use_vision_test_runtime(
    corona_vision_reblur_tests
    corona_vision_reblur_edsl_tests
    corona_vision_reblur_replay
    corona_vision_relax_tests
    corona_vision_relax_scene_tests
    corona_vision_shader_binding_tests
    corona_vision_skinned_geometry_tests
    corona_vision_engine_scene_tests
    corona_vision_shared_display_tests
    corona_vision_restir_math_tests
    corona_vision_restir_history_tests
    corona_vision_restir_estimator_tests
)


corona_tests_use_local_temp()
