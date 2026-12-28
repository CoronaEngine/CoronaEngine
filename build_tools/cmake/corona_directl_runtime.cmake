# DirectL opens these files dynamically, outside the linker's DLL dependency graph.
set(CORONA_DIRECTL_RUNTIME_FILES
    DirectLRayTracingBackend.dll DirectLRayTracing.ptx cudart64_13.dll
    configs/display_profiles.json configs/scene_presets.json
    maps/catalog.json maps/optical.dlmap maps/viewpoint.dlmap
    assets/scenes/lego/scene.sog assets/scenes/garden/scene.sog)

function(corona_stage_directl_runtime target destination)
    set(_src "${CORONA_DIRECTL_BUILD}/bin")
    set(_dst "$<TARGET_FILE_DIR:${destination}>/directl")
    foreach(_file IN LISTS CORONA_DIRECTL_RUNTIME_FILES)
        if(NOT EXISTS "${_src}/${_file}")
            message(FATAL_ERROR "Missing DirectL runtime file ${_file}. Run python tools/lightfield/prepare.py build")
        endif()
        get_filename_component(_dir "${_file}" DIRECTORY)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_dst}/${_dir}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_src}/${_file}" "${_dst}/${_file}"
            VERBATIM)
    endforeach()
endfunction()
