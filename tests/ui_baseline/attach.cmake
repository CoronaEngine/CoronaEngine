# External P0 consumer. Configure the engine with CMAKE_PROJECT_CoronaEngine_INCLUDE
# pointing here, or include this file from a common project hook.
function(corona_add_ui_baseline)
    if(NOT WIN32 OR NOT CORONA_ENABLE_CEF OR NOT TARGET corona_ui_system)
        message(FATAL_ERROR "The UI baseline requires Windows and CORONA_ENABLE_CEF=ON")
    endif()
    add_executable(corona_ui_baseline EXCLUDE_FROM_ALL
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/capture.cpp" "${PROJECT_SOURCE_DIR}/src/shared_data_hub.cpp")
    target_include_directories(corona_ui_baseline PRIVATE
        "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/src"
        "${PROJECT_SOURCE_DIR}/src/systems/ui" "${CEF_ROOT}" "${CEF_INCLUDE_DIR}")
    target_link_libraries(corona_ui_baseline PRIVATE corona_ui_system corona_display_system
        corona_script_system corona::resource::manager corona::dynamic_binding corona::imgui
        EnTT::EnTT nlohmann_json::nlohmann_json Vulkan::Headers)
    target_compile_features(corona_ui_baseline PRIVATE cxx_std_20)
    set_target_properties(corona_ui_baseline PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:corona-gpu-runtime>")
    corona_install_cef_runtime(corona_ui_baseline)
    horizon_install_vulkan_runtime(corona_ui_baseline)
endfunction()
cmake_language(DEFER CALL corona_add_ui_baseline)
