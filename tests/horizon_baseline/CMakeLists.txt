cmake_minimum_required(VERSION 4.0)
project(CoronaHorizonBaseline LANGUAGES CXX)

# Use separate build trees for the two installed SDKs. No engine build or window is required.
find_package(Horizon CONFIG REQUIRED)
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
find_program(SLANGC NAMES slangc REQUIRED)
set(BASELINE_REFERENCE "" CACHE PATH "Optional results directory from the previous SDK")

add_executable(horizon_baseline baseline.cpp)
target_compile_features(horizon_baseline PRIVATE cxx_std_20)
target_link_libraries(horizon_baseline PRIVATE Horizon::Horizon)
horizon_install_runtime_deps(horizon_baseline)

set(systems "${CMAKE_CURRENT_SOURCE_DIR}/../../src/systems")
function(compile_stage name file stage language)
    set(output "${CMAKE_CURRENT_BINARY_DIR}/${name}.spv")
    set(options)
    if(language STREQUAL "glsl")
        list(APPEND options -allow-glsl)
    endif()
    add_custom_command(OUTPUT "${output}"
        COMMAND "${SLANGC}" -lang ${language} "${file}" -stage ${stage} -entry main
            -target spirv -profile spirv_1_5 -emit-spirv-directly ${options} -o "${output}"
        DEPENDS "${file}" "${SLANGC}" VERBATIM)
    target_sources(horizon_baseline PRIVATE "${output}")
endfunction()

compile_stage(ui_vertex "${CMAKE_CURRENT_SOURCE_DIR}/ui_input.slang" vertex slang)
compile_stage(ui_fragment "${systems}/ui/shaders/ui_quad_frag.slang" fragment slang)
foreach(name IN ITEMS optics_ui_warp optics_composite image_readback)
    compile_stage(${name} "${systems}/optics/shaders/${name}.comp.glsl" compute glsl)
endforeach()
compile_stage(composite "${systems}/display/shaders/composite.comp.glsl" compute glsl)

enable_testing()
add_test(NAME horizon.offscreen COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/verify.py"
    "$<TARGET_FILE:horizon_baseline>" "${CMAKE_CURRENT_BINARY_DIR}/results"
    --reference "${BASELINE_REFERENCE}" --sdk "${Horizon_DIR}" --compiler "${SLANGC}")
set_tests_properties(horizon.offscreen PROPERTIES TIMEOUT 120)
