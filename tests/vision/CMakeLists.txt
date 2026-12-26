function(vision_add_test target source name)
    add_executable(${target} ${source})
    target_include_directories(${target} PRIVATE ${PROJECT_SOURCE_DIR}/src/vision)
    target_link_libraries(${target} PRIVATE vision-all_libs)
    corona_use_vision_test_runtime(${target})
    horizon_install_vulkan_runtime(${target})
    add_test(NAME ${name} COMMAND ${target})
    set_tests_properties(${name} PROPERTIES
        WORKING_DIRECTORY "$<TARGET_FILE_DIR:${target}>"
        RUN_SERIAL TRUE TIMEOUT 300)
endfunction()

vision_add_test(test-material-energy test_material_energy.cpp VisionMaterialEnergyTests)
vision_add_test(test-material-reset test_material_reset.cpp VisionMaterialResetTests)
vision_add_test(test-shader-graph-lifecycle test_shader_graph_lifecycle.cpp VisionShaderGraphLifecycleTests)

corona_tests_use_local_temp()
