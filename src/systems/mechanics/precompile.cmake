include_guard(GLOBAL)
include(CMakeDependentOption)
cmake_dependent_option(CORONA_MECHANICS_PRECOMPILE
    "Build and embed Horizon compute modules for Mechanics" ON
    "NOT CMAKE_CROSSCOMPILING" OFF)

# Share the exact same kernel objects between the host compiler and the
# runtime. Only the tool uses the offline target profile.
function(corona_embed_mechanics consumer objects)
    if(NOT CORONA_MECHANICS_PRECOMPILE)
        return()
    endif()
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    set(dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    target_compile_definitions(${objects} PRIVATE CORONA_MECHANICS_EMBED_SPIRV)
    target_compile_definitions(${consumer} PRIVATE CORONA_MECHANICS_EMBED_SPIRV)
    add_executable(corona_mechanics_compiler "${dir}/precompile.cpp")
    target_link_libraries(corona_mechanics_compiler PRIVATE ${objects})
    target_compile_definitions(corona_mechanics_compiler PRIVATE CORONA_MECHANICS_EMBED_SPIRV)
    set_target_properties(corona_mechanics_compiler PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/shader-tools")
    # A package update can replace DLLs without relinking the compiler. Stage
    # the current SDK immediately before running it, including Slang itself.
    set(sdk_runtime "")
    if(WIN32 AND Horizon_PACKAGE_RUNTIME_DIR)
        file(GLOB sdk_runtime CONFIGURE_DEPENDS "${Horizon_PACKAGE_RUNTIME_DIR}/*.dll")
    endif()
    file(GLOB builtins CONFIGURE_DEPENDS "${Horizon_BUILTIN_SLANG_DIR}/*.slang")
    # Reconfiguring after a rollback must also catch older SDK file times.
    set(identity "${Horizon_DIR}\n")
    foreach(input IN LISTS sdk_runtime builtins)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
        file(SHA256 "${input}" digest)
        string(APPEND identity "${input} ${digest}\n")
    endforeach()
    set(fingerprint "${CMAKE_CURRENT_BINARY_DIR}/mechanics-shaders/sdk.txt")
    file(CONFIGURE OUTPUT "${fingerprint}" CONTENT "@identity@" @ONLY)
    if(TARGET corona-gpu-runtime)
        list(APPEND sdk_runtime "$<TARGET_FILE:corona-gpu-runtime>")
    endif()
    if(sdk_runtime)
        set(copy_runtime COMMAND ${CMAKE_COMMAND} -E copy_if_different ${sdk_runtime}
            "$<TARGET_FILE_DIR:corona_mechanics_compiler>")
    endif()
    set(output "${CMAKE_CURRENT_BINARY_DIR}/mechanics-shaders/$<CONFIG>")
    set(modules "${output}/mechanics_spirv.cpp")
    add_custom_command(OUTPUT "${modules}"
        ${copy_runtime}
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${Horizon_BUILTIN_SLANG_DIR}"
            "$<TARGET_FILE_DIR:corona_mechanics_compiler>/slang"
        COMMAND Python3::Interpreter "${dir}/embed_spirv.py" "$<TARGET_FILE:corona_mechanics_compiler>" "${modules}"
        DEPENDS corona_mechanics_compiler ${sdk_runtime} ${builtins} "${fingerprint}"
            "${dir}/gpu_shader_cache.cpp.in" "${dir}/embed_spirv.py"
        COMMENT "Compiling Mechanics kernels with Horizon (offline)" VERBATIM)
    target_sources(${consumer} PRIVATE "${modules}")
    target_include_directories(${consumer} PRIVATE "${dir}")
endfunction()
