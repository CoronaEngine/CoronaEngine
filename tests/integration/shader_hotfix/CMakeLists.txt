include(corona_shader_library)

# All edited files stay in the build tree, including the watched C++ wrapper.
set(fixture "${CMAKE_CURRENT_BINARY_DIR}/fixture")
file(MAKE_DIRECTORY "${fixture}/detail")
foreach(source probe.cpp probe.slang offset.slang)
    configure_file("${source}" "${fixture}/${source}" COPYONLY)
endforeach()
configure_file("${PROJECT_SOURCE_DIR}/src/vision/render_core/denoiser/ReBLUR/nrd_arithmetic.slang"
    "${fixture}/nrd_arithmetic.slang" COPYONLY)
if(NOT EXISTS "${fixture}/detail/value.slang")
    file(WRITE "${fixture}/detail/value.slang" "#define PROBE_OFFSET 1.0f\n")
endif()

set(test corona_vision_shader_hotfix_tests)
add_executable(${test} main.cpp "${fixture}/probe.cpp")
target_include_directories(${test} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(${test} PRIVATE corona-gpu-runtime corona-hotfix-runtime)
target_compile_definitions(${test} PRIVATE PROBE_DIRECTORY=u8"${fixture}")
corona_shader_library(${test} BASE_DIR "${fixture}" FILE probe.slang ALIAS corona_hotfix_probe)
corona_add_hotfix_patch(${test} SOURCES "${fixture}/probe.cpp")
corona_hotfix_shader_library(${test}-hotfix ${test})
corona_use_vision_test_runtime(${test})
horizon_install_vulkan_runtime(${test})
add_test(NAME VisionShaderHotfixTests COMMAND ${test})
set_tests_properties(VisionShaderHotfixTests PROPERTIES
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:${test}>" TIMEOUT 300 RUN_SERIAL TRUE
    FAIL_REGULAR_EXPRESSION "Validation Error|VUID-")
corona_tests_use_local_temp()
