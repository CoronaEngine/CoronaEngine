# Reusable by a headless SDL event source. No concrete HTML backend or renderer.
add_library(corona_input_router STATIC input_router.cpp sdl/sdl_utils.cpp)
target_compile_features(corona_input_router PUBLIC cxx_std_20)
target_include_directories(corona_input_router PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(corona_input_router PUBLIC SDL3::SDL3-static)

# Native shell, panel layout, input routing and presentation.
set(UI_SYSTEM_SOURCES
    ui_system.cpp
    ui_host.h
    ui_host.cpp
    ui_frame_runner.cpp
    display_config.cpp
    camera_viewport_manager.cpp
    panel_manager.cpp
    panel_resize_policy.cpp

    imgui/imgui_draw_packet.cpp
    imgui/imgui_input_layout.cpp
    imgui/imgui_platform.cpp
    imgui/imgui_renderer.cpp
    imgui/imgui_ui.cpp
    imgui/imgui_workspace.cpp

    vulk/vulkan_backend.cpp
    vulk/quad_compositor.cpp
    vulk/ui_texture_registry.cpp
    vulk/paint_upload.cpp

    sdl/sdl_window_manager.cpp

    # Compile the UI's ImGui into this archive so consumers that also link
    # Vision's private ImGui bundle never pull two copies of the same symbols.
    ${PROJECT_SOURCE_DIR}/third_party/imgui/imgui.cpp
    ${PROJECT_SOURCE_DIR}/third_party/imgui/imgui_draw.cpp
    ${PROJECT_SOURCE_DIR}/third_party/imgui/imgui_tables.cpp
    ${PROJECT_SOURCE_DIR}/third_party/imgui/imgui_widgets.cpp
    ${PROJECT_SOURCE_DIR}/third_party/imgui/backends/imgui_impl_sdl3.cpp

    ${PROJECT_SOURCE_DIR}/src/host/ui/vulk/vulkan_backend.h
    ${PROJECT_SOURCE_DIR}/src/host/ui/vulk/quad_compositor.h
)


corona_add_system(ui
    SOURCES ${UI_SYSTEM_SOURCES}
    DEPENDENCIES
        corona::reflection
        corona::events
        corona::host_services
        corona-gpu-runtime
        corona::system::display
        corona::system::network
        corona::system::mechanics
        corona_input_router
        corona::resource::manager
        assimp::assimp
        nlohmann_json::nlohmann_json
    INCLUDE_DIRS
        ${CMAKE_CURRENT_SOURCE_DIR}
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
    )
else()
    find_package(Threads REQUIRED)
    target_link_libraries(corona_ui_system PUBLIC
        ${CMAKE_DL_LIBS}
        Threads::Threads
    )
    if(APPLE)
        target_link_libraries(corona_ui_system PUBLIC
            "-framework Cocoa"
            "-framework Metal"
        )
    endif()
endif()

target_compile_definitions(corona_ui_system PUBLIC VK_NO_PROTOTYPES)
target_include_directories(corona_ui_system PRIVATE
    ${PROJECT_SOURCE_DIR}/third_party/imgui)

ocarina_shader_library(corona_ui_system STAGE vertex FILES shaders/ui_quad_vert.slang)
ocarina_shader_library(corona_ui_system STAGE fragment FILES shaders/ui_quad_frag.slang)
