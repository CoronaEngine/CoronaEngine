# The Web interface and the editor services are gone; the CEF layer itself stays, because the
# frontend and its interface are going to be redesigned on top of it. What remains here is the
# browser/OSR/paint plumbing, the ImGui shell, and the Vulkan presentation path.
set(UI_SYSTEM_SOURCES
    ui_system.cpp
    ui_host.h
    ui_host.cpp
    ui_frame_runner.cpp
    display_config.cpp
    camera_viewport_manager.cpp
    panel_resize_policy.cpp

    # CEF plumbing kept for the redesigned interface: process/OSR lifecycle, browser tabs,
    # paint upload and the shared-texture probe.
    cef/browser_manager.h
    cef/browser_manager.cpp
    cef/browser_ui.cpp
    cef/cef_app.cpp
cef/dynamic_bridge.h
cef/dynamic_bridge.cpp
    cef/cef_client.cpp
    cef/cef_osr_mode.cpp
    cef/cef_paint_upload.cpp
    cef/cef_runtime.cpp
    cef/cef_shared_texture_probe.cpp
    cef/popup_overlay.cpp

    imgui/imgui_draw_packet.cpp
    imgui/imgui_platform.cpp
    imgui/imgui_renderer.cpp
    imgui/imgui_ui.cpp
    imgui/imgui_workspace.cpp

    vulk/vulkan_backend.cpp
    vulk/quad_compositor.cpp
    vulk/browser_manager_vulkan.cpp

    sdl/sdl_utils.cpp
    sdl/sdl_window_manager.cpp

    # Compile the UI's ImGui into this archive so consumers that also link
    # Vision's private ImGui bundle never pull two copies of the same symbols.
    ${PROJECT_SOURCE_DIR}/third_party/imgui/imgui.cpp
    ${PROJECT_SOURCE_DIR}/third_party/imgui/imgui_draw.cpp
    ${PROJECT_SOURCE_DIR}/third_party/imgui/imgui_tables.cpp
    ${PROJECT_SOURCE_DIR}/third_party/imgui/imgui_widgets.cpp
    ${PROJECT_SOURCE_DIR}/third_party/imgui/backends/imgui_impl_sdl3.cpp

    ${PROJECT_SOURCE_DIR}/src/host/ui/vulk/vulkan_backend.h
    ${PROJECT_SOURCE_DIR}/src/host/ui/cef/cef_runtime.h
    ${PROJECT_SOURCE_DIR}/src/host/ui/vulk/quad_compositor.h
)


corona_add_system(ui
    SOURCES ${UI_SYSTEM_SOURCES}
    DEPENDENCIES
        corona::dynamic_binding
        corona::events
        corona::host_services
        corona-gpu-runtime
        corona::system::display
        corona::system::network
        corona::system::mechanics
        # CEF_LINK_LIBRARIES carries platform-specific entries: the wrapper plus
        # libcef.lib on Windows, libcef.so on Linux, and the system frameworks on
        # macOS, where the framework is loaded at run time instead of linked.
        ${CEF_LINK_LIBRARIES}
        SDL3::SDL3-static
        corona::resource::manager
        assimp::assimp
        nlohmann_json::nlohmann_json
    INCLUDE_DIRS
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/cef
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
target_include_directories(corona_ui_system PRIVATE
    ${PROJECT_SOURCE_DIR}/third_party/imgui)

target_compile_definitions(corona_ui_system PUBLIC CORONA_ENABLE_CEF=1)

helicon_compile_shaders(corona_ui_system
    DEPENDS "${PROJECT_SOURCE_DIR}/src/systems/common/raster_geometry.slang"
    RASTER_PAIRS shaders/ui_quad.pipeline.hpp shaders/ui_quad_vert.slang shaders/ui_quad_frag.slang
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated_shaders"
)
