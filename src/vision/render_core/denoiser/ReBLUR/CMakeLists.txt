include(corona_shader_library)
add_subdirectory(scheduler)
add_library(vision-reblur-kernels STATIC filter.cpp modulator.cpp prepass.cpp
    temporal_accumulator.cpp history_fix.cpp spatial_filter.cpp temporal_stabilizer.cpp
    edsl_spatial.cpp edsl_history_fix.cpp edsl_temporal.cpp edsl_conversion.cpp edsl_nrd.cpp
    edsl_nrd_math.cpp)
corona_shader_library(vision-reblur-kernels FILE nrd_arithmetic.slang ALIAS corona_reblur_math)
target_link_libraries(vision-reblur-kernels PUBLIC vision-base vision-math vision-reblur-scheduler)
target_compile_definitions(vision-reblur-kernels PUBLIC VISION_REBLUR_EDSL=1)
vision_add_plugin(ReBLUR CATEGORY denoiser SOURCES reblur.cpp DEPENDENCE vision-reblur-kernels)
corona_hotfix_shader_library(vision-denoiser-ReBLUR-hotfix vision-reblur-kernels edsl_nrd_math.cpp)
