
function(vision_add_test name)
    cmake_parse_arguments(TEST "" "" "SOURCES" ${ARGN})
    add_executable(${name}  ${TEST_SOURCES})
    target_link_libraries(${name} vision-all_libs)
    set_target_properties(${name} PROPERTIES
            PUBLIC_HEADER "${HEADER_FILES}"
            LIBRARY_OUTPUT_DIRECTORY ${CMAKE_LIBRARY_OUTPUT_DIRECTORY}
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}
            WINDOWS_EXPORT_ALL_SYMBOLS ON)
endfunction()

vision_add_test(test-material-energy SOURCES test_material_energy.cpp)
vision_add_test(test-material-reset SOURCES test_material_reset.cpp)

vision_add_test(test-shader-graph-lifecycle SOURCES test_shader_graph_lifecycle.cpp)
add_dependencies(test-shader-graph-lifecycle
    vision-material-principled_bsdf
    vision-light-directional
    vision-shadernode-number)
