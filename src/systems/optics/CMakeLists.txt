# ==============================================================================
# Optics System
# ==============================================================================

corona_add_system(optics
    SOURCES
        optics_system.cpp
        vision_settings.cpp
        vision/vision_material_adapter.cpp
        vision/vision_material_adapter.h
        vision/vision_medium_adapter.cpp
        vision/vision_medium_adapter.h
        vision/vision_geometry_adapter.cpp
        vision/vision_geometry_adapter.h
        vision/vision_camera_adapter.cpp
        vision/vision_camera_adapter.h
        vision/vision_light_adapter.cpp
        vision/vision_light_adapter.h
        vision/vision_render_mode_config.cpp
        vision/vision_render_mode_config.h
        ${PROJECT_SOURCE_DIR}/src/systems/optics/vision_pipeline_key.h
        ${PROJECT_SOURCE_DIR}/src/systems/optics/vision_scene_resource.h
        vision/vision_interop_lifetime.h
        vision/vision_auto_exposure.h
        vision/vision_display_sampling.h
        vision/vision_skinning_bridge.cpp
        vision/vision_skinning_bridge.h
        vision/vision_shared_buffer.h
        vision/vision_zero_copy_bridge.cpp
        vision/vision_zero_copy_bridge.h
    DEPENDENCIES
        corona_window_protocol
        corona-gpu-runtime
        corona::resource::manager
    INCLUDE_DIRS
        ${CMAKE_SOURCE_DIR}/src/vision
)

# Public Optics headers only forward-declare Vision types.
target_link_libraries(corona_optics_system PRIVATE vision-all_libs)
if(CORONA_ENABLE_DIRECTL)
    target_compile_definitions(corona_optics_system PRIVATE CORONA_ENABLE_DIRECTL=1)
endif()
ocarina_shader_library(corona_optics_system STAGE compute FILES shaders/image_readback.comp.glsl)

# The OpticsSystem translation unit exceeds MSVC's default COFF
# section limit in Debug builds. Restrict /bigobj to that compiler and source
# file so other toolchains and compilation units retain their normal flags.
if(MSVC)
    set_source_files_properties(
        optics_system.cpp
        PROPERTIES COMPILE_OPTIONS "/bigobj"
    )
endif()
