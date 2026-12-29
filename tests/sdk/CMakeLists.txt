add_executable(corona_sdk_api_smoke package_smoke/main.c)
target_compile_features(corona_sdk_api_smoke PRIVATE c_std_11)
set_target_properties(corona_sdk_api_smoke PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(corona_sdk_api_smoke PRIVATE corona::sdk)
add_test(NAME SdkCApiSmoke COMMAND corona_sdk_api_smoke)
# The build-tree smoke executable needs FFmpeg for both SDK linkage modes.
if(COMMAND corona_resource_copy_runtime_dlls)
    corona_resource_copy_runtime_dlls(corona_sdk_api_smoke)
endif()

if(NOT CORONA_SDK_SHARED)
target_link_libraries(corona_sdk_api_smoke PRIVATE CoronaEngine)
# Regression adapters are linked only into tests against the native static SDK.
add_library(corona_scene_fixture STATIC
    scene_fixture/actor.cpp
    scene_fixture/audio.cpp
    scene_fixture/base_types.cpp
    scene_fixture/camera.cpp
    scene_fixture/engine.cpp
    scene_fixture/internal.cpp
    scene_fixture/material.cpp
    scene_fixture/model.cpp
    scene_fixture/scene.cpp
    scene_fixture/screenshot.cpp
    scene_fixture/trigger.cpp
)
target_compile_features(corona_scene_fixture PRIVATE cxx_std_20)
target_link_libraries(corona_scene_fixture PRIVATE corona::sdk corona::reflection corona::vendor::ktm)
target_include_directories(corona_scene_fixture PRIVATE ${PROJECT_SOURCE_DIR}/src/sdk)
add_executable(corona_sdk_c_api_tests test_c_api.c)
target_compile_features(corona_sdk_c_api_tests PRIVATE c_std_11)
set_target_properties(corona_sdk_c_api_tests PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(corona_sdk_c_api_tests PRIVATE corona_scene_fixture corona::sdk)
if(NOT CORONA_SDK_SHARED)
    target_link_libraries(corona_sdk_c_api_tests PRIVATE CoronaEngine)
endif()
if(COMMAND corona_resource_copy_runtime_dlls)
    corona_resource_copy_runtime_dlls(corona_sdk_c_api_tests)
endif()
add_test(NAME SdkCApiTests COMMAND corona_sdk_c_api_tests)
set_tests_properties(SdkCApiTests PROPERTIES TIMEOUT 120)

add_executable(corona_sdk_c_api_layout_tests test_c_api_layout.cpp)
target_compile_features(corona_sdk_c_api_layout_tests PRIVATE cxx_std_20)
target_include_directories(corona_sdk_c_api_layout_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME SdkCApiLayoutTests COMMAND corona_sdk_c_api_layout_tests)

add_executable(corona_sdk_c_api_threads_tests test_c_api_threads.cpp)
target_compile_features(corona_sdk_c_api_threads_tests PRIVATE cxx_std_20)
target_link_libraries(corona_sdk_c_api_threads_tests PRIVATE corona_scene_fixture corona::sdk)
if(NOT CORONA_SDK_SHARED)
    target_link_libraries(corona_sdk_c_api_threads_tests PRIVATE CoronaEngine)
endif()
if(COMMAND corona_resource_copy_runtime_dlls)
    corona_resource_copy_runtime_dlls(corona_sdk_c_api_threads_tests)
endif()
add_test(NAME SdkCApiThreadsTests COMMAND corona_sdk_c_api_threads_tests)
set_tests_properties(SdkCApiThreadsTests PROPERTIES TIMEOUT 120)
set(_corona_c_api_model "${PROJECT_SOURCE_DIR}/CoronaEditor/assets/wolf/fbx/Wolf.fbx")
if(EXISTS "${_corona_c_api_model}")
    add_test(NAME SdkCApiModelTests COMMAND corona_sdk_c_api_tests "${_corona_c_api_model}")
    set_tests_properties(SdkCApiModelTests PROPERTIES TIMEOUT 180)
endif()

endif()

# SHARED SDK: 测试只能链接 DLL，不能再链静态 CoronaEngine（否则进程里有两份引擎状态）。
if(CORONA_SDK_SHARED)
    get_property(_corona_sdk_exes DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_t IN LISTS _corona_sdk_exes)
        get_target_property(_libs ${_t} LINK_LIBRARIES)
        if(_libs)
            list(REMOVE_ITEM _libs CoronaEngine)
            set_target_properties(${_t} PROPERTIES LINK_LIBRARIES "${_libs}")
        endif()
        # Static SDK tests stage runtime DLLs beside their executables. Keep those
        # DLLs out of the shared consumer's search path when switching builds.
        set_target_properties(${_t} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:corona_sdk>")
    endforeach()
endif()

if(CORONA_SDK_SHARED AND MSVC)
    if(CMAKE_CONFIGURATION_TYPES)
        set(_corona_sdk_multi_config 1)
    else()
        set(_corona_sdk_multi_config 0)
    endif()
    string(REGEX REPLACE "/bin/Host[^/]+/[^/]+/cl\\.exe$" "" _corona_sdk_vc_root
           "${CMAKE_C_COMPILER}")
    string(REGEX REPLACE "^.*/bin/([^/]+)/[^/]+/mt\\.exe$" "\\1" _corona_sdk_sdk_version
           "${CMAKE_MT}")
    string(REGEX REPLACE "/bin/[^/]+/[^/]+/mt\\.exe$" "" _corona_sdk_sdk_root
           "${CMAKE_MT}")
    add_test(NAME SdkInstalledPackageSmoke
             COMMAND ${CMAKE_COMMAND}
                     -DBUILD_DIR=${CMAKE_BINARY_DIR}
                     -DCONFIG=$<CONFIG>
                     "-DGENERATOR=${CMAKE_GENERATOR}"
                     "-DC_COMPILER=${CMAKE_C_COMPILER}"
                     -DMULTI_CONFIG=${_corona_sdk_multi_config}
                     "-DVC_ROOT=${_corona_sdk_vc_root}"
                     "-DSDK_ROOT=${_corona_sdk_sdk_root}"
                     "-DSDK_VERSION=${_corona_sdk_sdk_version}"
                     "-DMT=${CMAKE_MT}"
                     "-DRC_COMPILER=${CMAKE_RC_COMPILER}"
                     "-DPYTHON_EXECUTABLE=${Python_EXECUTABLE}"
                     -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/package_smoke
                     -DINSTALL_DIR=${CMAKE_BINARY_DIR}/sdk-package-smoke
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/package_smoke/run_package_smoke.cmake)
    set_tests_properties(SdkInstalledPackageSmoke PROPERTIES TIMEOUT 300)
endif()

if(CORONA_SDK_SHARED AND UNIX AND NOT APPLE)
    if(CMAKE_CONFIGURATION_TYPES)
        set(_corona_sdk_multi_config 1)
    else()
        set(_corona_sdk_multi_config 0)
    endif()
    add_test(NAME SdkInstalledPackageSmoke
             COMMAND ${CMAKE_COMMAND}
                     -DBUILD_DIR=${CMAKE_BINARY_DIR}
                     -DCONFIG=$<CONFIG>
                     "-DGENERATOR=${CMAKE_GENERATOR}"
                     "-DC_COMPILER=${CMAKE_C_COMPILER}"
                     "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
                     -DMULTI_CONFIG=${_corona_sdk_multi_config}
                     "-DPYTHON_EXECUTABLE=${Python_EXECUTABLE}"
                     "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/package_smoke"
                     "-DINSTALL_DIR=${CMAKE_BINARY_DIR}/sdk-package-smoke"
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/package_smoke/run_package_smoke.cmake)
    set_tests_properties(SdkInstalledPackageSmoke PROPERTIES TIMEOUT 300)
endif()

if(CORONA_SDK_SHARED AND WIN32)
    get_filename_component(_corona_sdk_linker_dir "${CMAKE_LINKER}" DIRECTORY)
    find_program(_corona_sdk_dumpbin NAMES dumpbin HINTS "${_corona_sdk_linker_dir}")
    if(_corona_sdk_dumpbin)
        add_test(NAME SdkSharedExports
                 COMMAND ${CMAKE_COMMAND}
                         "-DDUMPBIN=${_corona_sdk_dumpbin}"
                         "-DDLL=$<TARGET_FILE:corona_sdk>"
                         -P ${CMAKE_CURRENT_SOURCE_DIR}/check_shared_exports.cmake)
    endif()
endif()

# The C++ SDK is not a shared ABI product: these consumers run against the static/full SDK.
if(NOT CORONA_SDK_SHARED)
add_executable(corona_sdk_c_api_scene_tests test_c_api_scene.cpp)
target_compile_features(corona_sdk_c_api_scene_tests PRIVATE cxx_std_20)
target_link_libraries(corona_sdk_c_api_scene_tests PRIVATE corona_scene_fixture
    corona::sdk CoronaEngine)
if(COMMAND corona_resource_copy_runtime_dlls)
    corona_resource_copy_runtime_dlls(corona_sdk_c_api_scene_tests)
endif()
add_test(NAME SdkCApiSceneTests COMMAND corona_sdk_c_api_scene_tests)
set_tests_properties(SdkCApiSceneTests PROPERTIES TIMEOUT 180)

add_executable(corona_sdk_types_tests test_types.cpp)
target_link_libraries(corona_sdk_types_tests PRIVATE corona::sdk)
add_test(NAME SdkTypesTests COMMAND corona_sdk_types_tests)

# Instantiating the runtime pulls the FFmpeg-backed parsers transitively; without their DLLs the
# process blocks on the Windows loader dialog instead of failing, which looks like a hang.
add_executable(corona_sdk_engine_tests test_engine.cpp)
if(CORONA_SDK_SHARED)
    target_link_libraries(corona_sdk_engine_tests PRIVATE corona::sdk)
else()
    target_link_libraries(corona_sdk_engine_tests PRIVATE corona::sdk CoronaEngine)
endif()
corona_resource_copy_runtime_dlls(corona_sdk_engine_tests)
add_test(NAME SdkEngineTests COMMAND corona_sdk_engine_tests)
set_tests_properties(SdkEngineTests PROPERTIES TIMEOUT 120)

add_executable(corona_sdk_scene_tests test_scene.cpp)
target_link_libraries(corona_sdk_scene_tests PRIVATE corona::sdk CoronaEngine)
corona_resource_copy_runtime_dlls(corona_sdk_scene_tests)
add_test(NAME SdkSceneTests COMMAND corona_sdk_scene_tests)

if(CORONA_ENABLE_PYTHON)
# End-to-end: the Python wrapper package drives the scene SDK through the dynamic registry.
if(NOT Python_BASE_PREFIX)
    message(FATAL_ERROR
        "[tests/sdk] SdkPythonBridgeTests needs Python_BASE_PREFIX (corona_python.cmake) to point "
        "the embedded interpreter at its standard library")
endif()
add_executable(corona_sdk_python_smoke_tests test_python_sdk_smoke.cpp)
target_link_libraries(corona_sdk_python_smoke_tests PRIVATE
    corona::sdk_full
    CoronaEngine
    Python::Python
    corona_python_plugin_core
    corona::host::plugin_host
)
target_compile_definitions(corona_sdk_python_smoke_tests PRIVATE
    CORONA_TEST_PYTHON_HOME="${Python_BASE_PREFIX}"
    CORONA_TEST_PYTHON_EXE="${Python_EXECUTABLE}"
    CORONA_TEST_EMBEDDED_PYTHON="${PROJECT_SOURCE_DIR}/embedded_python"
)
if(COMMAND corona_resource_copy_runtime_dlls)
    corona_resource_copy_runtime_dlls(corona_sdk_python_smoke_tests)
endif()
if(WIN32)
    # Py_InitializeFromConfig needs the interpreter DLL next to the executable; the SDK tests do
    # not link the script system, so nothing else deploys it.
    file(GLOB _corona_python_dlls "${Python_BASE_PREFIX}/python3*.dll")
    if(_corona_python_dlls)
        add_custom_command(TARGET corona_sdk_python_smoke_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_corona_python_dlls}
                    "$<TARGET_FILE_DIR:corona_sdk_python_smoke_tests>"
        )
    endif()
endif()
add_test(NAME SdkPythonBridgeTests COMMAND corona_sdk_python_smoke_tests)
set_tests_properties(SdkPythonBridgeTests PROPERTIES TIMEOUT 120)

# End-to-end: the project service opens a project archive, the engine builds the scene, and a live
# edit travels back through project.save into the same archive.
if(NOT Python_BASE_PREFIX)
    message(FATAL_ERROR
        "[tests/sdk] SdkProjectServiceTests needs Python_BASE_PREFIX (corona_python.cmake) to point "
        "the embedded interpreter at its standard library")
endif()
add_executable(corona_sdk_project_service_tests test_project_service_e2e.cpp)
target_include_directories(corona_sdk_project_service_tests PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(corona_sdk_project_service_tests PRIVATE
    corona::editor_reflection
    corona::reflection
    corona::sdk_full
    CoronaEngine
    Python::Python
    corona_python_plugin_core
    corona::host::plugin_host
)
target_compile_definitions(corona_sdk_project_service_tests PRIVATE
    CORONA_TEST_PYTHON_HOME="${Python_BASE_PREFIX}"
    CORONA_TEST_PYTHON_EXE="${Python_EXECUTABLE}"
    CORONA_TEST_EMBEDDED_PYTHON="${PROJECT_SOURCE_DIR}/embedded_python"
)
if(COMMAND corona_resource_copy_runtime_dlls)
    corona_resource_copy_runtime_dlls(corona_sdk_project_service_tests)
endif()
if(WIN32)
    file(GLOB _corona_signal_python_dlls "${Python_BASE_PREFIX}/python3*.dll")
    if(_corona_signal_python_dlls)
        add_custom_command(TARGET corona_sdk_project_service_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_corona_signal_python_dlls}
                    "$<TARGET_FILE_DIR:corona_sdk_project_service_tests>"
        )
    endif()
endif()
add_test(NAME SdkProjectServiceTests COMMAND corona_sdk_project_service_tests)
set_tests_properties(SdkProjectServiceTests PROPERTIES TIMEOUT 120)
endif()  # CORONA_ENABLE_PYTHON

# Scene systems are DAG-only: the removed CORONA_SYSTEMS_DAG=0 switch must not select a
# per-system-thread assembly, and tick() must wait for the shared boundary.
add_executable(corona_sdk_engine_dag_tests test_engine_dag.cpp)
target_link_libraries(corona_sdk_engine_dag_tests PRIVATE corona::sdk CoronaEngine)
corona_resource_copy_runtime_dlls(corona_sdk_engine_dag_tests)
add_test(NAME SdkEngineDagTests COMMAND corona_sdk_engine_dag_tests)

add_executable(corona_sdk_transform_tests test_transform_runtime.cpp)
target_link_libraries(corona_sdk_transform_tests PRIVATE corona::sdk CoronaEngine)
corona_resource_copy_runtime_dlls(corona_sdk_transform_tests)
add_test(NAME SdkTransformMechanicsTests COMMAND corona_sdk_transform_tests mechanics)
add_test(NAME SdkTransformGeometryTests COMMAND corona_sdk_transform_tests geometry)
add_test(NAME SdkTransformAcousticsTests COMMAND corona_sdk_transform_tests acoustics)
add_test(NAME SdkTransformCappedTests COMMAND corona_sdk_transform_tests capped)
add_test(NAME SdkTransformSceneRuntimeTests COMMAND corona_sdk_transform_tests scene)
set_tests_properties(SdkTransformCappedTests PROPERTIES ENVIRONMENT "CORONA_OPTICS_MAX_FPS=1")
set_tests_properties(SdkEngineDagTests PROPERTIES TIMEOUT 120)

# 多场景独立性：同一引擎里两个场景的 actor/camera/environment 互不影响。
add_executable(corona_sdk_multi_scene_tests
    test_multi_scene.cpp
)
target_link_libraries(corona_sdk_multi_scene_tests PRIVATE corona::sdk)
if(COMMAND corona_resource_copy_runtime_dlls)
    corona_resource_copy_runtime_dlls(corona_sdk_multi_scene_tests)
endif()
add_test(NAME SdkMultiSceneTests COMMAND corona_sdk_multi_scene_tests)

# 模型复用：一次异步导入，多个 actor 共享同一份资源。
add_executable(corona_sdk_model_reuse_tests
    test_model_reuse.cpp
)
target_link_libraries(corona_sdk_model_reuse_tests PRIVATE corona::sdk CoronaEngine)
if(COMMAND corona_resource_copy_runtime_dlls)
    corona_resource_copy_runtime_dlls(corona_sdk_model_reuse_tests)
endif()
set(_corona_sdk_reuse_model "${PROJECT_SOURCE_DIR}/CoronaEditor/assets/wolf/fbx/Wolf.fbx")
if(EXISTS "${_corona_sdk_reuse_model}")
    add_test(NAME SdkModelReuseTests COMMAND corona_sdk_model_reuse_tests "${_corona_sdk_reuse_model}")
endif()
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

# Concurrent SDK calls: the SDK's own tables must stay consistent under writers + readers.
add_executable(corona_sdk_scene_threads_tests test_scene_threads.cpp)
target_link_libraries(corona_sdk_scene_threads_tests PRIVATE corona::sdk CoronaEngine)
corona_resource_copy_runtime_dlls(corona_sdk_scene_threads_tests)
add_test(NAME SdkSceneThreadsTests COMMAND corona_sdk_scene_threads_tests)
set_tests_properties(SdkSceneThreadsTests PROPERTIES TIMEOUT 300)

add_executable(corona_sdk_environment_audio_tests test_environment_audio.cpp)
target_link_libraries(corona_sdk_environment_audio_tests PRIVATE corona::sdk CoronaEngine)
corona_resource_copy_runtime_dlls(corona_sdk_environment_audio_tests)
add_test(NAME SdkEnvironmentAudioTests COMMAND corona_sdk_environment_audio_tests)
set_tests_properties(SdkEnvironmentAudioTests PROPERTIES TIMEOUT 180)

# 物理 P0：ActorDesc::mechanics -> MechanicsDevice + profile 关联（无模型，无 GPU 依赖）。
add_executable(corona_sdk_mechanics_tests test_mechanics.cpp)
target_link_libraries(corona_sdk_mechanics_tests PRIVATE corona::sdk CoronaEngine)
corona_resource_copy_runtime_dlls(corona_sdk_mechanics_tests)
add_test(NAME SdkMechanicsTests COMMAND corona_sdk_mechanics_tests)
set_tests_properties(SdkMechanicsTests PROPERTIES TIMEOUT 180)

# 物理 P0 端到端：重力下落 + EnvironmentDesc.floor_y 落地。
add_executable(corona_sdk_physics_fall_tests test_physics_fall.cpp)
target_link_libraries(corona_sdk_physics_fall_tests PRIVATE corona::sdk CoronaEngine)
corona_resource_copy_runtime_dlls(corona_sdk_physics_fall_tests)
add_test(NAME SdkPhysicsFallTests COMMAND corona_sdk_physics_fall_tests)
set_tests_properties(SdkPhysicsFallTests PROPERTIES TIMEOUT 300)

# 动画 P0：公开入口的参数校验与未就绪状态映射。
add_executable(corona_sdk_animation_tests test_animation.cpp)
target_link_libraries(corona_sdk_animation_tests PRIVATE corona::sdk CoronaEngine)
corona_resource_copy_runtime_dlls(corona_sdk_animation_tests)
add_test(NAME SdkAnimationTests COMMAND corona_sdk_animation_tests)
set_tests_properties(SdkAnimationTests PROPERTIES TIMEOUT 180)

# The public headers must compile for a consumer that has ktm and nothing else.
add_executable(corona_sdk_header_consumer consumer.cpp)
target_include_directories(corona_sdk_header_consumer PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/src/sdk)
target_link_libraries(corona_sdk_header_consumer PRIVATE ktm::ktm)
target_compile_features(corona_sdk_header_consumer PRIVATE cxx_std_20)
add_test(NAME SdkHeaderConsumer COMMAND corona_sdk_header_consumer)

# No public header may include an engine header, a quoted path, or a dependency other than ktm.
add_test(NAME SdkHeaderGuard
         COMMAND ${CMAKE_COMMAND}
                 -DHEADER_DIR=${PROJECT_SOURCE_DIR}/include
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/check_headers.cmake)
endif()

if(NOT CORONA_SDK_SHARED)
    add_executable(corona_sdk_engine_system_provider_tests test_engine_system_provider.cpp)
    target_link_libraries(corona_sdk_engine_system_provider_tests PRIVATE corona::sdk CoronaEngine)
    add_test(NAME EngineSystemProviderTests COMMAND corona_sdk_engine_system_provider_tests)
    set_tests_properties(EngineSystemProviderTests PROPERTIES TIMEOUT 60)
endif()

# Ocarina looks for its built-in Slang modules beside the executable. Each
# SDK test must be runnable even when it is the only target built.
get_property(_sdk_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_target IN LISTS _sdk_targets)
    get_target_property(_type ${_target} TYPE)
    if(_type STREQUAL "EXECUTABLE")
        get_target_property(_links ${_target} LINK_LIBRARIES)
        if("corona::sdk" IN_LIST _links OR "CoronaEngine" IN_LIST _links)
            horizon_install_runtime_deps(${_target})
        endif()
    endif()
endforeach()
