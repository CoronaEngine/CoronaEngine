add_subdirectory(scheduler)
add_library(vision-reblur-kernels STATIC filter.cpp modulator.cpp prepass.cpp
    temporal_accumulator.cpp history_fix.cpp spatial_filter.cpp temporal_stabilizer.cpp
    reblur_spatial.cpp reblur_history_fix.cpp reblur_temporal.cpp reblur_conversion.cpp reblur_dispatch.cpp)
ocarina_shader_library(vision-reblur-kernels FILES reblur_arithmetic.slang)
# reblur_common.h includes the generated Slang header in consumers too.
get_target_property(_reblur_include vision-reblur-kernels OCARINA_SHADER_LIBRARY_INCLUDE_DIR)
target_include_directories(vision-reblur-kernels INTERFACE "${_reblur_include}")
target_link_libraries(vision-reblur-kernels PUBLIC vision-base vision-math vision-reblur-scheduler)
target_compile_definitions(vision-reblur-kernels PUBLIC VISION_REBLUR_EDSL=1)
vision_add_plugin(ReBLUR CATEGORY denoiser SOURCES reblur.cpp DEPENDENCE vision-reblur-kernels)
