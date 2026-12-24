execute_process(
    COMMAND "${Python_EXECUTABLE}" -B -c
            "from pathlib import Path; from build_tools.binary_dependencies import slang_root; print(slang_root(Path.cwd()).as_posix())"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    OUTPUT_VARIABLE _slang_root OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY)
find_program(PAPER_SLANGC NAMES slangc HINTS "${_slang_root}/bin" REQUIRED)

set(CORONA_MOB_LUT "${CMAKE_CURRENT_SOURCE_DIR}/mob_2x.f32" CACHE FILEPATH "Mob-FGSR 32x32x16 kernel weights")
set(_embedded "${CMAKE_CURRENT_BINARY_DIR}/paper_shaders.inl")
add_custom_command(OUTPUT "${_embedded}"
    COMMAND "${Python_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/embed.py"
            "${PAPER_SLANGC}" "${CORONA_MOB_LUT}" "${_embedded}"
    DEPENDS embed.py "${CORONA_MOB_LUT}" common.slang atmosphere.slang mob_fgsr.slang "${PAPER_SLANGC}"
    VERBATIM COMMENT "Compiling Hillaire and Mob-FGSR shaders")

add_library(corona-paper-rendering STATIC rendering.cpp rendering.h settings.h "${_embedded}")
set_property(SOURCE rendering.cpp APPEND PROPERTY OBJECT_DEPENDS "${_embedded}")
set_target_properties(corona-paper-rendering PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(corona-paper-rendering PUBLIC cxx_std_20)
target_include_directories(corona-paper-rendering PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(corona-paper-rendering PUBLIC corona-gpu-runtime)
if(MSVC)
    target_compile_options(corona-paper-rendering PRIVATE /utf-8 /bigobj /permissive-)
endif()
