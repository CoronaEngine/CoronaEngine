# ==============================================================================
# Display System
# ==============================================================================

corona_add_system(display
    SOURCES
        display_system.cpp
        default_surface.cpp
        presentation_surface.cpp
        # Surface completion tickets are declared next to the UI headers but carry no
        # CEF types; Display completes them, so it owns the implementation and stays
        # linkable on hosts that build without the CEF UI system.
        ${PROJECT_SOURCE_DIR}/src/systems/common/display_surface_lifecycle.cpp
    DEPENDENCIES
        corona-gpu-runtime
        corona::resource::manager
)

# The surface adapter uses Vulkan formats and extents. Horizon's public package
# no longer exposes the Vulkan SDK or volk headers.
target_link_libraries(corona_display_system PRIVATE Vulkan::Headers)
if(APPLE)
    set_source_files_properties(presentation_surface.cpp PROPERTIES LANGUAGE OBJCXX)
    set_target_properties(corona_display_system PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES)
    target_link_libraries(corona_display_system PRIVATE "-framework AppKit" "-framework QuartzCore")
elseif(UNIX)
    # The Linux presentation adapter queries the X11 window geometry directly.
    find_package(X11 REQUIRED)
    target_link_libraries(corona_display_system PRIVATE "${X11_X11_LIB}" X11)
endif()

helicon_compile_shaders(corona_display_system
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated_shaders"
)
