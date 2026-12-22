include(corona_shader_library)

corona_add_gpu_test(corona_vision_queue_interop_tests ../integration/test_vision_queue_interop.cpp)
add_test(NAME VisionQueueInteropTests COMMAND corona_vision_queue_interop_tests)

corona_add_gpu_test(corona_kernel_recording_tests
    kernel_main.cpp test_kernel_recording.cpp test_shader_library.cpp)
corona_shader_library(corona_kernel_recording_tests FILE shaders/channel.slang ALIAS corona_channel)
add_test(NAME KernelRecordingTests COMMAND corona_kernel_recording_tests)

corona_add_gpu_test(corona_shader_layout_tests test_embedded_stages.cpp)
# Reuse the checked stage outputs. Only the fixture's vertex input is test-specific.
corona_use_stages(corona_shader_layout_tests display optics ui)
corona_compile_spirv(corona_shader_layout_tests NAME ui_input SOURCE ../horizon_baseline/ui_input.slang
    LANGUAGE slang STAGE vertex ENTRY main PROFILE spirv_1_5
    LAYOUT "${CMAKE_CURRENT_SOURCE_DIR}/layouts/ui_input.slang.json")
get_target_property(slangc corona_shader_layout_tests CORONA_SPIRV_COMPILER)
set(CORONA_SHADER_REFERENCE "" CACHE PATH "Optional P0 offscreen results to compare byte-for-byte")
add_test(NAME ShaderLayoutTests COMMAND "${Python_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../horizon_baseline/verify.py"
    "$<TARGET_FILE:corona_shader_layout_tests>" "${CMAKE_CURRENT_BINARY_DIR}/results/$<CONFIG>"
    --reference "${CORONA_SHADER_REFERENCE}" --sdk "${Horizon_DIR}" --compiler "${slangc}")
set_tests_properties(VisionQueueInteropTests KernelRecordingTests ShaderLayoutTests PROPERTIES
    RUN_SERIAL TRUE TIMEOUT 180 FAIL_REGULAR_EXPRESSION "Validation Error|VUID-")

if(CMAKE_GENERATOR MATCHES "^Ninja")
    set(ninja_path "${CMAKE_MAKE_PROGRAM}")
else()
    get_filename_component(python_bin "${Python_EXECUTABLE}" DIRECTORY)
    find_program(ninja_path ninja HINTS "${python_bin}" REQUIRED NO_CMAKE_FIND_ROOT_PATH NO_CACHE)
endif()
add_test(NAME SpirvIncrementalTests COMMAND "${Python_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/test_spirv_incremental.py"
    --cmake "${CMAKE_COMMAND}" --ninja "${ninja_path}"
    --compiler "${slangc}" --temp "${CMAKE_CURRENT_BINARY_DIR}")
add_test(NAME ShaderLibraryIncrementalTests COMMAND "${Python_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/test_library_incremental.py"
    --cmake "${CMAKE_COMMAND}" --ninja "${ninja_path}"
    --generator-exe "$<TARGET_FILE:Horizon::ocarina_shader_header>" --horizon-dir "${Horizon_DIR}"
    --temp "${CMAKE_CURRENT_BINARY_DIR}")
set_tests_properties(SpirvIncrementalTests ShaderLibraryIncrementalTests PROPERTIES TIMEOUT 180)
corona_tests_use_local_temp()
