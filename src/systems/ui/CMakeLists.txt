# ImGui owns editor docking. Its draw data is rendered by Horizon into Display surfaces.
# Only the SDL3 platform backend is used; no stock ImGui renderer is linked.
set(UI_SYSTEM_SOURCES
    ui_system.cpp
    ui_frame_runner.cpp
    imgui/imgui_draw_packet.cpp
    imgui/imgui_renderer.cpp
    imgui/imgui_platform.cpp
    imgui/imgui_workspace.cpp
    imgui/imgui_ui.cpp
    ui_surface_lifecycle.cpp
    camera_viewport_manager.cpp
    panel_resize_policy.cpp
    collaborative_editor_runtime.cpp
    collaborative_editor_runtime.h

    vulk/vulkan_backend.cpp
    vulk/quad_compositor.cpp
    vulk/browser_manager_vulkan.cpp

    cef/browser_manager.cpp
    cef/bridge_worker.h
    cef/bridge_worker.cpp
    cef/actor_selection_routing.h
    cef/browser_ui.cpp
    cef/cef_app.cpp
    cef/cef_client.cpp
    editor_api/python_service_bridge.cpp
    editor_api/scene_model_node_service.cpp
    editor_api/scene_environment_service.cpp
    editor_api/actor_properties_service.cpp
    editor_api/camera_properties_service.cpp
    editor_api/camera_render_settings_service.cpp
    editor_api/scene_projection_service.cpp
    editor_api/resource_import_service.cpp
    editor_api/project_script_service.cpp
    cef/native_api_types.cpp
    cef/editor_paths.cpp
    cef/editor_actor_projection.cpp
    cef/editor_scene_projection.cpp
    cef/editor_camera_views.cpp
    cef/editor_scene_access.cpp
    cef/editor_actor_properties.cpp
    cef/editor_request_values.cpp
    cef/editor_platform_dialogs.cpp
    cef/editor_archive_snapshot.cpp
    cef/editor_scene_media.cpp
    cef/editor_network_state.cpp
    cef/editor_service_operations.cpp
    cef/editor_scene_service.cpp
    cef/scene_folder.cpp
    cef/scene_archive_rpc.cpp
    cef/cef_script_input.cpp
    cef/cef_renderer_bridge.cpp
    cef/cef_v8_binding.cpp
    cef/cef_window_operations.cpp
    cef/cef_runtime.cpp
    cef/cef_py_bind.cpp
    cef/cef_osr_mode.cpp
    cef/cef_paint_upload.cpp
    cef/cef_shared_texture_probe.cpp
    cef/popup_overlay.cpp

    sdl/sdl_utils.cpp
    sdl/sdl_window_manager.cpp

    # Internal headers (listed for IDE visibility, matching other systems).
    cef/browser_manager.h
    cef/browser_ui.h
    cef/cef_process.h
    cef/editor_scene_service.h
    cef/cef_script_input.h
    cef/cef_client.h
    cef/native_api_types.h
    cef/editor_paths.h
    cef/editor_actor_projection.h
    cef/editor_scene_projection.h
    cef/editor_camera_views.h
    cef/editor_scene_access.h
    cef/editor_actor_properties.h
    cef/editor_request_values.h
    cef/editor_platform_dialogs.h
    cef/editor_archive_snapshot.h
    cef/editor_network_state.h
    cef/editor_text_utils.h
    cef/native_editor_state.h
    cef/cef_editor_native_api_test_support.h
    cef/cef_osr_mode.h
    cef/cef_shared_texture_probe.h
    cef/popup_overlay.h
    editor_api/python_service_bridge.h
    editor_api/editor_api_services.h
    cef/scene_folder.h
    sdl/sdl_utils.h

    ${PROJECT_SOURCE_DIR}/include/corona/systems/ui/vulkan_backend.h
    ${PROJECT_SOURCE_DIR}/include/corona/systems/ui/cef_runtime.h
    ${PROJECT_SOURCE_DIR}/include/corona/systems/ui/quad_compositor.h
)


corona_add_system(ui
    SOURCES ${UI_SYSTEM_SOURCES}
    DEPENDENCIES
        Horizon
        corona::system::network
        corona::system::mechanics
        # CEF_LINK_LIBRARIES carries platform-specific entries: the wrapper plus
        # libcef.lib on Windows, libcef.so on Linux, and the system frameworks on
        # macOS, where the framework is loaded at run time instead of linked.
        ${CEF_LINK_LIBRARIES}
        SDL3::SDL3-static
        Python::Python
        nanobind-static
        corona::resource::manager
        assimp::assimp
        nlohmann_json::nlohmann_json
        corona::python::runtime
        corona::system::script
    INCLUDE_DIRS
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/cef
        ${CMAKE_CURRENT_SOURCE_DIR}/editor_api
        ${CEF_INCLUDE_DIR}
        ${CEF_ROOT}
)

# The UI system sits on top of the platform windowing and graphics APIs, so the
# system libraries it needs differ per host. Windows names them explicitly; POSIX
# gets the loader/threads pair every shared library needs.
if(WIN32)
    target_link_libraries(corona_ui_system PUBLIC
        ws2_32
        shlwapi
        ole32
        shell32
        dbghelp
        psapi
        version
        winmm
        bcrypt
        d3d11
        dxgi
    )
else()
    find_package(Threads REQUIRED)
    target_link_libraries(corona_ui_system PUBLIC
        ${CMAKE_DL_LIBS}
        Threads::Threads
    )
    if(APPLE)
        # The CEF compositor reads IOSurface-backed textures on macOS.
        target_link_libraries(corona_ui_system PUBLIC
            "-framework Cocoa"
            "-framework Metal"
            "-framework IOSurface"
        )
    endif()
endif()

target_compile_definitions(corona_ui_system PUBLIC VK_NO_PROTOTYPES)
target_link_libraries(corona_ui_system PRIVATE corona::imgui)

# UI consumes Script's headers directly (script_system.h, script_input.h, ...),
# so the Script include directory stays private to UI.
target_include_directories(corona_ui_system PRIVATE
    ${PROJECT_SOURCE_DIR}/src/systems/script/include
)

helicon_compile_shaders(corona_ui_system
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../common/raster_geometry.slang"
    RASTER_PAIRS shaders/ui_quad.pipeline.hpp shaders/ui_quad_vert.slang shaders/ui_quad_frag.slang
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated_shaders"
)

# UI and Script form a cycle: UI depends on the script system, and the Python module
# that the script system builds calls EngineScripts::BindCef, which UI implements
# (cef/cef_py_bind.cpp). MSVC's linker resolves that regardless of archive order;
# ld scans each archive once, so the UI archive has already been processed when the
# script archive asks for the symbol and the engine link fails with an undefined
# reference. LINK_INTERFACE_MULTIPLICITY is CMake's mechanism for exactly this:
# repeat the library in the dependents' link lines.
set_target_properties(corona_ui_system PROPERTIES LINK_INTERFACE_MULTIPLICITY 2)
