# Opt in via CMAKE_PROJECT_CoronaEngine_INCLUDE, including from a separate
# checkout. Keep the measured engine libraries and their compile flags intact.
function(corona_add_vision_baseline)
    add_executable(corona_vision_baseline EXCLUDE_FROM_ALL
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/capture.cpp")
    target_include_directories(corona_vision_baseline PRIVATE
        "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/src"
        "${PROJECT_SOURCE_DIR}/src/systems/optics" "${PROJECT_SOURCE_DIR}/src/vision")
    # Use the production scene systems directly. Keep the original link graph
    # for P0, which predates the split of scene and integrator plugins.
    if(TARGET vision-scene-plugins)
        target_sources(corona_vision_baseline PRIVATE "${PROJECT_SOURCE_DIR}/src/shared_data_hub.cpp")
        target_link_libraries(corona_vision_baseline PRIVATE
            corona_optics_system corona_geometry_system corona_script_system vision-all_libs)
    else()
        target_link_libraries(corona_vision_baseline PRIVATE corona::engine vision-all_libs)
    endif()
    set_target_properties(corona_vision_baseline PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:corona-gpu-runtime>")
    # corona-gpu-runtime already stages Horizon and slang/ next to the plugins.
    horizon_install_vulkan_runtime(corona_vision_baseline)
endfunction()
cmake_language(DEFER CALL corona_add_vision_baseline)
