add_library(vision-relax-filter STATIC filter.cpp modulator.cpp prepass.cpp temporal_accumulator.cpp
    history_fix.cpp history_clamping.cpp atrous.cpp)
target_include_directories(vision-relax-filter PUBLIC ${CMAKE_SOURCE_DIR}/src/vision)
target_link_libraries(vision-relax-filter PUBLIC Horizon::ocarina-native Horizon::ocarina-include)
vision_add_plugin(ReLAX CATEGORY denoiser DEPENDENCE vision-relax-filter SOURCES relax.cpp)
