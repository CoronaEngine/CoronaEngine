# Cross builds can supply the matching host library instead of loading the target binary.
if(PAPER_SLANG_LIBRARY)
    set(_slang "${PAPER_SLANG_LIBRARY}")
else()
    set(_slang "$<TARGET_FILE:Horizon::vendor::slang>")
endif()
set(_slang_dir "$<PATH:GET_PARENT_PATH,${_slang}>")
set(_embed "${CMAKE_COMMAND}" -E env
    --modify "PATH=path_list_prepend:${_slang_dir}"
    --modify "LD_LIBRARY_PATH=path_list_prepend:${_slang_dir}"
    --modify "DYLD_LIBRARY_PATH=path_list_prepend:${_slang_dir}"
    -- "${Python_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/embed.py" "${_slang}")

set(_weights "${CMAKE_CURRENT_SOURCE_DIR}/mob_2x.f32")
set(_embedded "${CMAKE_CURRENT_BINARY_DIR}/paper_shaders.inl")
add_custom_command(OUTPUT "${_embedded}"
    COMMAND ${_embed} "${_weights}" "${_embedded}"
    DEPENDS embed.py "${_weights}" common.slang atmosphere.slang mob_fgsr.slang "${_slang}"
    VERBATIM COMMENT "Compiling Hillaire and Mob-FGSR shaders")

add_library(corona-paper-rendering STATIC rendering.cpp rendering.h "${_embedded}")
set_property(SOURCE rendering.cpp APPEND PROPERTY OBJECT_DEPENDS "${_embedded}")
target_compile_definitions(corona-paper-rendering PUBLIC CORONA_ENABLE_FSR31=$<BOOL:${CORONA_ENABLE_FSR31}>)
if(CORONA_ENABLE_FSR31)
    set(_fsr_shaders "${CMAKE_CURRENT_BINARY_DIR}/fsr31_shaders.inl")
    file(GLOB_RECURSE _fsr_sources CONFIGURE_DEPENDS "fsr31/*.slang" "fsr31/amd/*.h")
    add_custom_command(OUTPUT "${_fsr_shaders}"
        COMMAND ${_embed} --fsr31 "${_fsr_shaders}"
        DEPENDS embed.py common.slang ${_fsr_sources} "${_slang}"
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
