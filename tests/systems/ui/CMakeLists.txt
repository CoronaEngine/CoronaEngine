find_package(Threads REQUIRED)
add_executable(corona_cpu_frame_mailbox_tests test_cpu_frame_mailbox.cpp)
target_include_directories(corona_cpu_frame_mailbox_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_features(corona_cpu_frame_mailbox_tests PRIVATE cxx_std_20)
target_link_libraries(corona_cpu_frame_mailbox_tests PRIVATE Threads::Threads)
add_test(NAME CpuFrameMailboxTests COMMAND corona_cpu_frame_mailbox_tests)

add_executable(corona_window_bindings_tests test_window_bindings.cpp
    ${PROJECT_SOURCE_DIR}/src/systems/common/display_surface_lifecycle.cpp)
target_include_directories(corona_window_bindings_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_features(corona_window_bindings_tests PRIVATE cxx_std_20)
target_link_libraries(corona_window_bindings_tests PRIVATE Threads::Threads)
add_test(NAME WindowBindingsTests COMMAND corona_window_bindings_tests)

if(TARGET corona_html_service)
    function(corona_add_html_test target name)
        add_executable(${target} ${ARGN})
        target_link_libraries(${target} PRIVATE corona::html)
        corona_install_cef_runtime(${target} STANDALONE)
        corona_copy_target_runtime_dlls(${target})
        if(APPLE)
            # The framework loader resolves CEF relative to the deployed bundle.
            add_test(NAME ${name}
                COMMAND "$<TARGET_FILE_DIR:${target}>/${target}.app/Contents/MacOS/${target}")
        else()
            add_test(NAME ${name} COMMAND ${target})
        endif()
        set_tests_properties(${name} PROPERTIES RUN_SERIAL TRUE TIMEOUT 90)
    endfunction()

    # The adapter accepts a fake service and needs no installed runtime or window.
    add_executable(corona_html_panel_content_tests test_html_panel_content.cpp)
    target_link_libraries(corona_html_panel_content_tests PRIVATE corona::html)
    add_test(NAME HtmlPanelContentTests COMMAND corona_html_panel_content_tests)

    corona_add_html_test(corona_html_service_tests HtmlServiceTests test_html_service.cpp)
    if(WIN32)
        # Pause the actual CEF UI worker for the deterministic mailbox saturation test.
        target_include_directories(corona_html_service_tests PRIVATE ${CEF_INCLUDE_DIR} ${CEF_ROOT})
    endif()
    if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # CEF can only initialize once per process. Give each scenario its own invocation.
        corona_add_html_test(corona_html_single_process_tests HtmlSingleProcessTests test_html_single_process.cpp)
        add_test(NAME HtmlSingleProcessStopTests COMMAND corona_html_single_process_tests --stop-on-start)
        add_test(NAME HtmlCpuOutputPolicyTests COMMAND corona_html_single_process_tests --reject-shared-texture)
        set(single_process_test_dir "${CMAKE_CURRENT_BINARY_DIR}/html-single-process")
        file(MAKE_DIRECTORY "${single_process_test_dir}")
        set(single_process_tests HtmlSingleProcessTests HtmlSingleProcessStopTests HtmlCpuOutputPolicyTests)
        if(WIN32)
            add_test(NAME HtmlDedicatedThreadTests COMMAND corona_html_single_process_tests --idle-host)
            list(APPEND single_process_tests HtmlDedicatedThreadTests)
        endif()
        set_tests_properties(${single_process_tests} PROPERTIES
            RUN_SERIAL TRUE TIMEOUT 45
            WORKING_DIRECTORY "${single_process_test_dir}"
            ENVIRONMENT "CORONA_CEF_ROOT_CACHE=${single_process_test_dir}/cef_root;CORONA_CEF_REMOTE_DEBUG_PORT=0;CORONA_CEF_FRAME_RATE=60")
        set_property(TEST HtmlCpuOutputPolicyTests APPEND PROPERTY ENVIRONMENT CORONA_CEF_ACCELERATED_OSR=1)

        add_test(NAME HtmlRejectChildTests COMMAND corona_html_single_process_tests --type=renderer)
        set_tests_properties(HtmlRejectChildTests PROPERTIES WILL_FAIL TRUE TIMEOUT 5)

        # Real SystemManager + HTML provider, without any UI provider or scene DAG.
        if(TARGET CoronaEngine)
            corona_add_html_test(corona_html_system_tests HtmlSystemTests test_html_system.cpp)
            target_link_libraries(corona_html_system_tests PRIVATE CoronaEngine)
            corona_use_vision_test_runtime(corona_html_system_tests)
            if(COMMAND corona_resource_copy_runtime_dlls)
                corona_resource_copy_runtime_dlls(corona_html_system_tests)
            endif()
            add_test(NAME HtmlSystemRollbackTests COMMAND corona_html_system_tests --fail-ui)
            set_tests_properties(HtmlSystemTests HtmlSystemRollbackTests PROPERTIES
                RUN_SERIAL TRUE TIMEOUT 90
                ENVIRONMENT "CORONA_CEF_ROOT_CACHE=${CMAKE_CURRENT_BINARY_DIR}/html-system-cache;CORONA_CEF_REMOTE_DEBUG_PORT=0")
            if(WIN32 AND TARGET corona_ui_system)
                corona_add_html_test(corona_html_dag_frame_tests HtmlDagFrameTests test_html_dag_frame.cpp)
                target_compile_definitions(corona_html_dag_frame_tests PRIVATE
                    HTML_DAG_PAGE="${CMAKE_CURRENT_SOURCE_DIR}/html_dag_frame.html")
                target_link_libraries(corona_html_dag_frame_tests PRIVATE corona_ui_system CoronaEngine)
                corona_use_vision_test_runtime(corona_html_dag_frame_tests)
                if(COMMAND corona_resource_copy_runtime_dlls)
                    corona_resource_copy_runtime_dlls(corona_html_dag_frame_tests)
                endif()
                add_test(NAME HtmlDagSceneTests COMMAND corona_html_dag_frame_tests --with-scene)
                add_test(NAME HtmlDagCancelStartTests COMMAND corona_html_dag_frame_tests --cancel-start)
                add_test(NAME HtmlDagTwoWindowsTests COMMAND corona_html_dag_frame_tests --two-windows)
                add_test(NAME HtmlWindowInputTests COMMAND corona_html_dag_frame_tests --window-input)
                add_test(NAME HtmlPlayerInputTests COMMAND corona_html_dag_frame_tests --player-input)
                set_tests_properties(HtmlDagFrameTests HtmlDagSceneTests HtmlDagCancelStartTests
                                     HtmlDagTwoWindowsTests HtmlWindowInputTests HtmlPlayerInputTests PROPERTIES
                    SKIP_RETURN_CODE 77 TIMEOUT 90 RUN_SERIAL TRUE
                    ENVIRONMENT "CORONA_CEF_ROOT_CACHE=${CMAKE_CURRENT_BINARY_DIR}/html-dag-cache;CORONA_CEF_REMOTE_DEBUG_PORT=0;CORONA_DISPLAY_WIDTH=640;CORONA_DISPLAY_HEIGHT=480;CORONA_GPU_AUDIT=1")
                set_property(TEST HtmlPlayerInputTests APPEND PROPERTY ENVIRONMENT CORONA_GAME_PROJECT=window-input-test)
            endif()
        endif()

        # Exercise the SDL event queue and browser without a native window.
        if(TARGET corona_input_router)
            corona_add_html_test(corona_html_sdl_input_tests HtmlSdlInputTests test_html_sdl_input.cpp)
            target_compile_definitions(corona_html_sdl_input_tests PRIVATE
                PANEL_INPUT_PAGE="${CMAKE_CURRENT_SOURCE_DIR}/panel_input.html")
            target_link_libraries(corona_html_sdl_input_tests PRIVATE corona_input_router)
            if(TARGET corona_sdk_full AND TARGET CoronaEngine)
                corona_add_html_test(corona_html_scene_wait_tests HtmlSceneWaitTests test_html_scene_wait.cpp)
                target_link_libraries(corona_html_scene_wait_tests PRIVATE
                    corona_input_router corona::scene_bridge corona::sdk_full CoronaEngine)
                corona_use_vision_test_runtime(corona_html_scene_wait_tests)
                if(COMMAND corona_resource_copy_runtime_dlls)
                    corona_resource_copy_runtime_dlls(corona_html_scene_wait_tests)
                endif()
                set_tests_properties(HtmlSceneWaitTests PROPERTIES
                    ENVIRONMENT "CORONA_CEF_ROOT_CACHE=${CMAKE_CURRENT_BINARY_DIR}/scene-wait-cache;CORONA_CEF_REMOTE_DEBUG_PORT=0")
            endif()
            set(sdl_input_test_dir "${CMAKE_CURRENT_BINARY_DIR}/html-sdl-input")
            file(MAKE_DIRECTORY "${sdl_input_test_dir}")
            set_tests_properties(HtmlSdlInputTests PROPERTIES
                WORKING_DIRECTORY "${sdl_input_test_dir}"
                ENVIRONMENT "CORONA_CEF_ROOT_CACHE=${sdl_input_test_dir}/cef_root;CORONA_CEF_REMOTE_DEBUG_PORT=0;CORONA_CEF_FRAME_RATE=60")
        endif()
    endif()

    # Exercise the SDK bindings and low-level CEF lifecycle.
    corona_add_html_test(corona_cef_async_script_tests CefAsyncScriptTests test_cef_async_script.cpp)
    target_compile_definitions(corona_cef_async_script_tests PRIVATE
        ASYNC_SCRIPT_PAGE="${CMAKE_CURRENT_SOURCE_DIR}/async_script.html")
    target_link_libraries(corona_cef_async_script_tests PRIVATE corona::reflection)
    corona_add_html_test(corona_cef_dynamic_binding_tests CefDynamicBindingTests
        test_cef_dynamic_binding.cpp
        ${PROJECT_SOURCE_DIR}/src/host/host_dynamic.cpp
    )
    corona_add_html_test(corona_cef_app_tests CefAppTests
        test_cef_app.cpp
        test_cef_lifecycle.cpp
    )
    if(WIN32)
        add_test(NAME CefLifecycleTests COMMAND corona_cef_app_tests --cef-lifecycle-test)
        add_test(NAME CefEarlyCloseTests COMMAND corona_cef_app_tests --cef-lifecycle-test --close-before-created)
        set_tests_properties(CefLifecycleTests CefEarlyCloseTests PROPERTIES
            RUN_SERIAL TRUE TIMEOUT 45
            WORKING_DIRECTORY "${single_process_test_dir}"
            ENVIRONMENT "CORONA_CEF_ROOT_CACHE=${single_process_test_dir}/cef_root;CORONA_CEF_REMOTE_DEBUG_PORT=0")
    endif()
    add_test(NAME HtmlPanelBridgeTests COMMAND corona_cef_dynamic_binding_tests --panel-bridge)
    set_tests_properties(HtmlPanelBridgeTests PROPERTIES RUN_SERIAL TRUE TIMEOUT 45)
    foreach(target IN ITEMS corona_cef_dynamic_binding_tests corona_cef_app_tests)
        target_include_directories(${target} PRIVATE
            ${PROJECT_SOURCE_DIR}/src/host/html ${CEF_INCLUDE_DIR} ${CEF_ROOT})
        target_link_libraries(${target} PRIVATE corona::reflection Horizon::logging)
    endforeach()

    add_executable(corona_dynamic_value_tests test_dynamic_value.cpp)
    target_link_libraries(corona_dynamic_value_tests PRIVATE corona::reflection)
    add_test(NAME DynamicValueTests COMMAND corona_dynamic_value_tests)

    add_executable(corona_cef_popup_overlay_tests
        test_cef_popup_overlay.cpp
        ${PROJECT_SOURCE_DIR}/src/host/html/cef/popup_overlay.cpp
    )
    target_include_directories(corona_cef_popup_overlay_tests
        PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/src/host/html
    )
    add_test(NAME CefPopupOverlayTests COMMAND corona_cef_popup_overlay_tests)
endif()

if(NOT TARGET corona_ui_system)
    corona_tests_use_local_temp()
    return()
endif()

add_executable(corona_window_events_tests test_window_events.cpp)
target_link_libraries(corona_window_events_tests PRIVATE corona_ui_system)
add_test(NAME WindowOnlyTests COMMAND corona_window_events_tests)
set_tests_properties(WindowOnlyTests PROPERTIES RUN_SERIAL TRUE TIMEOUT 30 SKIP_RETURN_CODE 77)

add_executable(corona_input_router_tests test_input_router.cpp)
target_link_libraries(corona_input_router_tests PRIVATE corona_input_router)
add_test(NAME InputRouterTests COMMAND corona_input_router_tests)
add_executable(corona_sdl_window_geometry_tests test_sdl_window_geometry.cpp)
target_link_libraries(corona_sdl_window_geometry_tests PRIVATE corona_input_router)
add_test(NAME SdlWindowGeometryTests COMMAND corona_sdl_window_geometry_tests)

add_executable(corona_ui_surface_lifecycle_tests
    test_ui_surface_lifecycle.cpp
)
target_link_libraries(corona_ui_surface_lifecycle_tests PRIVATE corona::system::display)
add_test(NAME UiSurfaceLifecycleTests
         COMMAND corona_ui_surface_lifecycle_tests)

add_executable(corona_mouse_move_dispatch_tests test_mouse_move_dispatch.cpp)
target_include_directories(corona_mouse_move_dispatch_tests
    PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
)
add_test(NAME MouseMoveDispatchTests COMMAND corona_mouse_move_dispatch_tests)

add_executable(corona_resource_cache_nowait_tests test_resource_cache_nowait.cpp)
target_link_libraries(corona_resource_cache_nowait_tests PRIVATE corona::resource::manager)
add_test(NAME ResourceCacheNowaitTests COMMAND corona_resource_cache_nowait_tests)

# 变换命令合并：LatestWins 只保留同 key 的最后一条命令，若调用方把 position/rotation/scale
# 分三次入队（编辑器的 transform patch 正是如此），只剩最后一个字段生效。这个测试驱动偏离
# 真实调用方的那种写法，断言三个字段都落地。
add_executable(corona_transform_command_merge_tests test_transform_command_merge.cpp)
target_include_directories(corona_transform_command_merge_tests
    PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(corona_transform_command_merge_tests PRIVATE corona::engine)
add_test(NAME TransformCommandMergeTests COMMAND corona_transform_command_merge_tests)

# 夹具写在 TEMP 时会被本机策略拒绝，统一指到构建目录。
corona_tests_use_local_temp()
