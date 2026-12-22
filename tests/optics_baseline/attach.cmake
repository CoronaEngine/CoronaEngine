# Consume each engine's exported headers and build ordering through its targets.
function(corona_add_optics_baseline)
    add_executable(corona_optics_baseline EXCLUDE_FROM_ALL
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/capture.cpp")
    target_include_directories(corona_optics_baseline PRIVATE
        "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(corona_optics_baseline PRIVATE
        corona_optics_system corona_geometry_system)
    if(COMMAND corona_use_stages)
        target_compile_definitions(corona_optics_baseline PRIVATE CORONA_RUNTIME_STAGES=1)
        set_property(TARGET corona_optics_baseline PROPERTY CORONA_FIXED_PLUGIN_TEST TRUE)
        target_sources(corona_optics_baseline PRIVATE "${PROJECT_SOURCE_DIR}/src/shared_data_hub.cpp")
        target_link_libraries(corona_optics_baseline PRIVATE corona_script_system vision-main)
    else()
        target_link_libraries(corona_optics_baseline PRIVATE corona::engine vision-all_libs)
    endif()
    if(MSVC)
        target_compile_options(corona_optics_baseline PRIVATE /bigobj)
    endif()
    set_target_properties(corona_optics_baseline PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:corona-gpu-runtime>")
    horizon_install_vulkan_runtime(corona_optics_baseline)
endfunction()
cmake_language(DEFER CALL corona_add_optics_baseline)
