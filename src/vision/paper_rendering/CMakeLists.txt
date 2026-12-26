execute_process(
    COMMAND "${Python_EXECUTABLE}" -B -c
            "from pathlib import Path; from build_tools.binary_dependencies import slang_root; print(slang_root(Path.cwd()).as_posix())"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    OUTPUT_VARIABLE _slang_root OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY)
find_program(PAPER_SLANGC NAMES slangc HINTS "${_slang_root}/bin" REQUIRED)

set(_weights "${CMAKE_CURRENT_SOURCE_DIR}/mob_2x.f32")
set(_embedded "${CMAKE_CURRENT_BINARY_DIR}/paper_shaders.inl")
add_custom_command(OUTPUT "${_embedded}"
    COMMAND "${Python_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/embed.py"
            "${PAPER_SLANGC}" "${_weights}" "${_embedded}"
    DEPENDS embed.py "${_weights}" common.slang atmosphere.slang mob_fgsr.slang "${PAPER_SLANGC}"
    VERBATIM COMMENT "Compiling Hillaire and Mob-FGSR shaders")

add_library(corona-paper-rendering STATIC rendering.cpp rendering.h "${_embedded}")
set_property(SOURCE rendering.cpp APPEND PROPERTY OBJECT_DEPENDS "${_embedded}")
target_compile_definitions(corona-paper-rendering PUBLIC CORONA_ENABLE_FSR31=$<BOOL:${CORONA_ENABLE_FSR31}>)
if(CORONA_ENABLE_FSR31)
    set(_fsr_shaders "${CMAKE_CURRENT_BINARY_DIR}/fsr31_shaders.inl")
    file(GLOB_RECURSE _fsr_sources CONFIGURE_DEPENDS "fsr31/*.slang" "fsr31/amd/*.h")
    add_custom_command(OUTPUT "${_fsr_shaders}"
        COMMAND "${Python_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/embed.py"
                "${PAPER_SLANGC}" --fsr31 "${_fsr_shaders}"
        DEPENDS embed.py common.slang ${_fsr_sources} "${PAPER_SLANGC}"
        VERBATIM COMMENT "Compiling FidelityFX Super Resolution 3.1 shaders")
    target_sources(corona-paper-rendering PRIVATE fsr31/fsr31.cpp "${_fsr_shaders}")
    set_property(SOURCE fsr31/fsr31.cpp APPEND PROPERTY OBJECT_DEPENDS "${_fsr_shaders}")
endif()
set_target_properties(corona-paper-rendering PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(corona-paper-rendering PUBLIC cxx_std_20)
target_include_directories(corona-paper-rendering PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(corona-paper-rendering PUBLIC corona-gpu-runtime)
if(MSVC)
    target_compile_options(corona-paper-rendering PRIVATE /utf-8 /bigobj /permissive-)
endif()
