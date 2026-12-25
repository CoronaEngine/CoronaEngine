# ==============================================================================
# Display System
# ==============================================================================

add_library(corona_surface_protocol STATIC
    default_surface.cpp
    ${PROJECT_SOURCE_DIR}/src/systems/common/display_surface_lifecycle.cpp)
target_include_directories(corona_surface_protocol PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_compile_features(corona_surface_protocol PUBLIC cxx_std_20)

corona_add_system(display
    SOURCES
        display_system.cpp
        ../common/image/image_reader.cpp
        presentation_surface.cpp
    DEPENDENCIES
        corona_surface_protocol
        corona-gpu-runtime
        corona::resource::manager
)

# The surface adapter uses Vulkan formats and extents. Horizon's public package
# no longer exposes the Vulkan SDK or volk headers.
target_link_libraries(corona_display_system PRIVATE Vulkan::Headers)
ocarina_shader_library(corona_display_system STAGE compute FILES shaders/composite.comp.glsl)
if(APPLE)
    set_source_files_properties(presentation_surface.cpp PROPERTIES LANGUAGE OBJCXX)
    set_target_properties(corona_display_system PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES)
    target_link_libraries(corona_display_system PRIVATE "-framework AppKit" "-framework QuartzCore")
elseif(UNIX)
    # The Linux presentation adapter queries the X11 window geometry directly.
    find_package(X11 REQUIRED)
    target_link_libraries(corona_display_system PRIVATE "${X11_X11_LIB}" X11)
endif()
