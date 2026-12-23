# CEF 侧运行时调用能力：真实浏览器上下文里调 coronaNative。
add_executable(corona_cef_dynamic_binding_tests
    test_cef_dynamic_binding.cpp
    ${PROJECT_SOURCE_DIR}/src/host/host_dynamic.cpp
    ${PROJECT_SOURCE_DIR}/src/core/shared_data_hub.cpp
)
target_include_directories(corona_cef_dynamic_binding_tests
    PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
            ${PROJECT_SOURCE_DIR}/src/host/ui
)
target_link_libraries(corona_cef_dynamic_binding_tests
    PRIVATE corona_ui_system corona::reflection corona::resource::manager
)
horizon_install_runtime_deps(corona_cef_dynamic_binding_tests)
add_custom_command(TARGET corona_cef_dynamic_binding_tests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<IF:$<CONFIG:Debug>,${CEF_ROOT}/Debug/libcef.dll,${CEF_ROOT}/Release/libcef.dll>"
            "$<TARGET_FILE_DIR:corona_cef_dynamic_binding_tests>/libcef.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<IF:$<CONFIG:Debug>,${CEF_ROOT}/Debug/chrome_elf.dll,${CEF_ROOT}/Release/chrome_elf.dll>"
            "$<TARGET_FILE_DIR:corona_cef_dynamic_binding_tests>/chrome_elf.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<IF:$<CONFIG:Debug>,${CEF_ROOT}/Debug/v8_context_snapshot.bin,${CEF_ROOT}/Release/v8_context_snapshot.bin>"
            "$<TARGET_FILE_DIR:corona_cef_dynamic_binding_tests>/v8_context_snapshot.bin"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CEF_RES_DIR}" "$<TARGET_FILE_DIR:corona_cef_dynamic_binding_tests>"
    VERBATIM
)
add_test(NAME CefDynamicBindingTests COMMAND corona_cef_dynamic_binding_tests)
add_executable(corona_dynamic_value_tests
    test_dynamic_value.cpp
)
target_link_libraries(corona_dynamic_value_tests PRIVATE corona::reflection)
target_include_directories(corona_dynamic_value_tests
    PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
)
add_test(NAME DynamicValueTests COMMAND corona_dynamic_value_tests)

add_executable(corona_cef_app_tests
    test_cef_app.cpp
    test_cef_lifecycle.cpp
    ${PROJECT_SOURCE_DIR}/src/core/shared_data_hub.cpp
)
target_include_directories(corona_cef_app_tests
    PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
            ${PROJECT_SOURCE_DIR}/src/host/ui
)
target_link_libraries(corona_cef_app_tests
    PRIVATE corona_ui_system corona::resource::manager
)
# Both CEF fixtures copy their resources after linking. Parallel builds must
# not publish the two directory trees to the same paths.
set_target_properties(corona_cef_app_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/cef-app")
horizon_install_runtime_deps(corona_cef_app_tests)
add_custom_command(TARGET corona_cef_app_tests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<IF:$<CONFIG:Debug>,${CEF_ROOT}/Debug/libcef.dll,${CEF_ROOT}/Release/libcef.dll>"
            "$<TARGET_FILE_DIR:corona_cef_app_tests>/libcef.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<IF:$<CONFIG:Debug>,${CEF_ROOT}/Debug/chrome_elf.dll,${CEF_ROOT}/Release/chrome_elf.dll>"
            "$<TARGET_FILE_DIR:corona_cef_app_tests>/chrome_elf.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<IF:$<CONFIG:Debug>,${CEF_ROOT}/Debug/v8_context_snapshot.bin,${CEF_ROOT}/Release/v8_context_snapshot.bin>"
            "$<TARGET_FILE_DIR:corona_cef_app_tests>/v8_context_snapshot.bin"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CEF_RES_DIR}" "$<TARGET_FILE_DIR:corona_cef_app_tests>"
    VERBATIM
)
add_test(NAME CefAppTests COMMAND corona_cef_app_tests)

add_executable(corona_cef_popup_overlay_tests
    test_cef_popup_overlay.cpp
    ${PROJECT_SOURCE_DIR}/src/host/ui/cef/popup_overlay.cpp
)
target_include_directories(corona_cef_popup_overlay_tests
    PRIVATE ${PROJECT_SOURCE_DIR}/src/host/ui
)
add_test(NAME CefPopupOverlayTests COMMAND corona_cef_popup_overlay_tests)

# 源码级棘轮：CEF 位图的通道序必须在「纹理格式声明 / view 侧转换 / popup 侧转换」三处保持一致，
# 否则只改一边（例如换 SBGRA8_UNORM 却忘了 popup 也会转换）会让浮层颜色错乱而无测试变红。
# 本仓环境没有 pytest，因此该文件带 __main__ 入口，可直接被 ctest 执行。
add_test(NAME CefTextureChannelOrderTests
    COMMAND ${Python_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_cef_texture_channel_order.py
)

add_executable(corona_ui_surface_lifecycle_tests
    test_ui_surface_lifecycle.cpp
)
target_link_libraries(corona_ui_surface_lifecycle_tests PRIVATE corona::system::display)
add_test(NAME UiSurfaceLifecycleTests
         COMMAND corona_ui_surface_lifecycle_tests)

add_executable(corona_camera_viewport_manager_tests
    test_camera_viewport_manager.cpp
)
target_include_directories(corona_camera_viewport_manager_tests
    PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
)
add_test(NAME CameraViewportManagerTests
         COMMAND corona_camera_viewport_manager_tests)

# 面板缩放「合并应用」策略：纯函数（无 SDL/CEF 依赖），因此不需要注入任何运行时。
add_executable(corona_panel_resize_policy_tests
    test_panel_resize_policy.cpp
    ${PROJECT_SOURCE_DIR}/src/host/ui/panel_resize_policy.cpp
)
target_include_directories(corona_panel_resize_policy_tests
    PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
)
add_test(NAME PanelResizePolicyTests
         COMMAND corona_panel_resize_policy_tests)

add_executable(corona_mouse_move_dispatch_tests test_mouse_move_dispatch.cpp)
target_include_directories(corona_mouse_move_dispatch_tests
    PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
)
add_test(NAME MouseMoveDispatchTests COMMAND corona_mouse_move_dispatch_tests)

# CEF 绘制缓冲上传决策：同样是纯函数，钉住"推迟纹理重建"的语义（避免行错位斜切与空纹理帧）。
add_executable(corona_cef_paint_upload_tests
    test_cef_paint_upload.cpp
    ${PROJECT_SOURCE_DIR}/src/host/ui/cef/cef_paint_upload.cpp
)
target_include_directories(corona_cef_paint_upload_tests
    PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
)
add_test(NAME CefPaintUploadTests
         COMMAND corona_cef_paint_upload_tests)

add_executable(corona_resource_cache_nowait_tests test_resource_cache_nowait.cpp)
target_link_libraries(corona_resource_cache_nowait_tests PRIVATE corona::resource::manager)
add_test(NAME ResourceCacheNowaitTests COMMAND corona_resource_cache_nowait_tests)

# 编辑器状态派发契约：所有 handler 只在 owner（CEF UI）线程执行，跨线程调用必须
# marshal 且有界等待；唯一的两条例外是 owner 正阻塞等 Python（就地执行，交接协议）
# 和还没有 owner 线程（CEF 未起，加锁就地执行）。纯头文件实现，不需要 CEF 运行时。
add_executable(corona_imgui_draw_packet_tests
    test_imgui_draw_packet.cpp
    ${PROJECT_SOURCE_DIR}/src/host/ui/imgui/imgui_draw_packet.cpp)
target_include_directories(corona_imgui_draw_packet_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/host/ui)
target_link_libraries(corona_imgui_draw_packet_tests PRIVATE corona::imgui)
add_test(NAME ImGuiDrawPacketTests COMMAND corona_imgui_draw_packet_tests)

add_executable(corona_imgui_workspace_tests
    test_imgui_workspace.cpp
    ${PROJECT_SOURCE_DIR}/src/host/ui/imgui/imgui_workspace.cpp)
target_include_directories(corona_imgui_workspace_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/host/ui)
target_link_libraries(corona_imgui_workspace_tests PRIVATE corona::imgui)
add_test(NAME ImGuiWorkspaceTests COMMAND corona_imgui_workspace_tests)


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
