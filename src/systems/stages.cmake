include_guard(GLOBAL)
include(corona_spirv)

# One producer per group even when several consumers need the same modules.
# Explicitly building corona_spirv_stages also checks dormant spatial variants
# and checks the UI ABI on configurations that don't ship CEF.
add_custom_target(corona_spirv_stages)
function(_corona_stage group file language stage)
    set(target "corona_${group}_stages")
    if(NOT TARGET "${target}")
        add_custom_target("${target}")
        add_dependencies(corona_spirv_stages "${target}")
    endif()
    get_filename_component(symbol "${file}" NAME_WE)
    set(source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/${file}")
    corona_compile_spirv("${target}" NAME "${symbol}" SOURCE "${source}"
        LANGUAGE "${language}" STAGE "${stage}" ENTRY main PROFILE spirv_1_5
        LAYOUT "${source}.json")
endfunction()

function(corona_use_stages target)
    foreach(group IN LISTS ARGN)
        set(producer "corona_${group}_stages")
        add_dependencies("${target}" "${producer}")
        get_target_property(dir "${producer}" CORONA_SPIRV_OUTPUT_DIR)
        cmake_path(GET dir PARENT_PATH root)
        target_include_directories("${target}" PRIVATE "${root}")
    endforeach()
endfunction()

_corona_stage(display display/shaders/composite.comp.glsl glsl compute)
_corona_stage(optics optics/shaders/image_readback.comp.glsl glsl compute)
_corona_stage(optics optics/shaders/optics_composite.comp.glsl glsl compute)
_corona_stage(optics optics/shaders/optics_ui_warp.comp.glsl glsl compute)
_corona_stage(follow optics/shaders/follow_camera_vert.slang slang vertex)
_corona_stage(follow optics/shaders/follow_camera_frag.slang slang fragment)
_corona_stage(ui ../host/ui/shaders/ui_quad_vert.slang slang vertex)
_corona_stage(ui ../host/ui/shaders/ui_quad_frag.slang slang fragment)

# E39001: the two multiview SSBOs alias set 1 binding 0. Compile for ABI
# coverage only until the resources and access pattern have been reviewed.
foreach(variant interleave multiview per_rgb single)
    _corona_stage(spatial "optics/shaders/spatial_ui_persp_${variant}.comp.glsl" glsl compute)
endforeach()
