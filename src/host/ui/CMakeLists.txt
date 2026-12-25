# Native display settings, SDL windows and input. No page or image adapter.
corona_add_system(ui
    SOURCES
        window_system.cpp
        ui_host.cpp
        window_input.cpp
        display_config.cpp
        sdl/sdl_window_manager.cpp
        sdl/sdl_utils.cpp
        sdl/sdl_window_geometry.cpp
    DEPENDENCIES
        corona::host_services
        corona_window_protocol
        SDL3::SDL3-static
        nlohmann_json::nlohmann_json
)
