add_library(vision-integrator INTERFACE)

add_subdirectory(restir)

vision_add_plugin(pt CATEGORY integrator SOURCES pt.cpp)
if(CORONA_ENABLE_DIRECTL)
    add_subdirectory(../../lightfield/directl_backend directl_backend)
    vision_add_plugin(directl CATEGORY integrator DEPENDENCE corona_directl_backend
                      SOURCES directl.cpp)
    target_compile_options(vision-integrator-directl PRIVATE /bigobj /EHsc)
    add_custom_target(corona_directl_runtime)
    corona_stage_directl_runtime(corona_directl_runtime vision-integrator-directl)
    add_dependencies(vision-integrator-directl corona_directl_runtime)
endif()
vision_add_plugin(rt CATEGORY integrator DEPENDENCE "vision-integrator-ReSTIR" SOURCES rt.cpp)
