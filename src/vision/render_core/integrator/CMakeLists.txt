add_library(vision-integrator INTERFACE)

add_subdirectory(restir)

vision_add_plugin(pt CATEGORY integrator SOURCES pt.cpp)
vision_add_plugin(rt CATEGORY integrator DEPENDENCE "vision-integrator-ReSTIR" SOURCES rt.cpp)
