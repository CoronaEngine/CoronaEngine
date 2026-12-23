add_subdirectory(scheduler)
add_library(vision-reblur-kernels STATIC filter.cpp modulator.cpp prepass.cpp
    temporal_accumulator.cpp history_fix.cpp spatial_filter.cpp temporal_stabilizer.cpp
    edsl_spatial.cpp edsl_history_fix.cpp edsl_temporal.cpp edsl_conversion.cpp edsl_nrd.cpp)
ocarina_shader_library(vision-reblur-kernels FILES nrd_arithmetic.slang)
# edsl_nrd_common.h includes the generated Slang header in consumers too.
get_target_property(_reblur_include vision-reblur-kernels OCARINA_SHADER_LIBRARY_INCLUDE_DIR)
target_include_directories(vision-reblur-kernels INTERFACE "${_reblur_include}")
target_link_libraries(vision-reblur-kernels PUBLIC vision-base vision-math vision-reblur-scheduler)
target_compile_definitions(vision-reblur-kernels PUBLIC VISION_REBLUR_EDSL=1)
vision_add_plugin(ReBLUR CATEGORY denoiser SOURCES reblur.cpp DEPENDENCE vision-reblur-kernels)
