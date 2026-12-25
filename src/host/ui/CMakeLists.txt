# Reusable by a headless SDL event source. No concrete HTML backend or renderer.
add_library(corona_input_router STATIC input_router.cpp sdl/sdl_utils.cpp sdl/sdl_window_geometry.cpp)
target_compile_features(corona_input_router PUBLIC cxx_std_20)
target_include_directories(corona_input_router PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(corona_input_router PUBLIC SDL3::SDL3-static)

# The SDL shell owns windows and input only. The surface protocol contains
# completion tickets and CPU frame readers, with no graphics dependency.
corona_add_system(ui
    SOURCES
        ui_system.cpp
        ui_host.cpp
        ui_frame_runner.cpp
        display_config.cpp
        panel_manager.cpp
        sdl/sdl_window_manager.cpp
    DEPENDENCIES
        corona::host_services
        corona_surface_protocol
        corona_input_router
        nlohmann_json::nlohmann_json
)
