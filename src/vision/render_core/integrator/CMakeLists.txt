add_library(vision-integrator INTERFACE)

add_subdirectory(restir)

vision_add_plugin(pt CATEGORY integrator SOURCES pt.cpp)
if(CORONA_ENABLE_DIRECTL)
    add_subdirectory(../../lightfield/directl_backend directl_backend)
    vision_add_plugin(directl CATEGORY integrator DEPENDENCE corona_directl_backend
                      SOURCES directl.cpp)
    target_compile_options(vision-integrator-directl PRIVATE /bigobj /EHsc)
    set(_directl_src "${CORONA_DIRECTL_BUILD}/bin")
    set(_directl_dst "$<TARGET_FILE_DIR:vision-integrator-directl>/directl")
    foreach(_file IN ITEMS
            DirectLRayTracingBackend.dll DirectLRayTracing.ptx cudart64_13.dll
            configs/display_profiles.json configs/scene_presets.json
            maps/catalog.json maps/optical.dlmap maps/viewpoint.dlmap
            assets/scenes/lego/scene.sog assets/scenes/garden/scene.sog)
        if(NOT EXISTS "${_directl_src}/${_file}")
            message(FATAL_ERROR "Missing DirectL runtime file ${_file}. Run python tools/lightfield/prepare.py build")
        endif()
        get_filename_component(_dir "${_file}" DIRECTORY)
        set_property(TARGET vision-integrator-directl APPEND PROPERTY LINK_DEPENDS "${_directl_src}/${_file}")
        add_custom_command(TARGET vision-integrator-directl POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_directl_dst}/${_dir}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_directl_src}/${_file}" "${_directl_dst}/${_file}"
            VERBATIM)
    endforeach()
endif()
vision_add_plugin(rt CATEGORY integrator DEPENDENCE "vision-integrator-ReSTIR" SOURCES rt.cpp)
