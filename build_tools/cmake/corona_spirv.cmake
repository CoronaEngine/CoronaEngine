include_guard(GLOBAL)

option(CORONA_SPIRV_VALIDATE "Validate generated SPIR-V and retain its disassembly" OFF)

# Resolve the compiler once for the build host. The target-side Horizon package
# provides the Slang runtime but does not ship the command-line compiler.
function(_corona_spirv_host)
    get_property(_slangc GLOBAL PROPERTY CORONA_HOST_SLANGC)
    if(NOT _slangc)
        get_filename_component(_repo "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../.." ABSOLUTE)
        if(Python_EXECUTABLE)
            set(_python "${Python_EXECUTABLE}")
        else()
            find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
            set(_python "${Python3_EXECUTABLE}")
        endif()
        execute_process(
            COMMAND "${_python}" -B -c
                "from pathlib import Path; from build_tools.binary_dependencies import slang_root; print((slang_root(Path.cwd()) / 'bin' / 'slangc').as_posix())"
            WORKING_DIRECTORY "${_repo}"
            OUTPUT_VARIABLE _slangc OUTPUT_STRIP_TRAILING_WHITESPACE
            COMMAND_ERROR_IS_FATAL ANY)
        if(CMAKE_HOST_WIN32)
            string(APPEND _slangc ".exe")
        endif()
        if(NOT EXISTS "${_slangc}")
            message(FATAL_ERROR "Missing host compiler ${_slangc}. Run build_tools/dev.py install first.")
        endif()
        get_filename_component(_bin "${_slangc}" DIRECTORY)
        file(GLOB _runtime CONFIGURE_DEPENDS
            "${_bin}/slang*.dll" "${_bin}/../lib/libslang*.so*" "${_bin}/../lib/libslang*.dylib")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_repo}/build_tools/binary_dependencies.py")
        set_property(GLOBAL PROPERTY CORONA_HOST_SLANGC "${_slangc}")
        set_property(GLOBAL PROPERTY CORONA_HOST_SLANG_RUNTIME "${_runtime}")
        set_property(GLOBAL PROPERTY CORONA_SPIRV_PYTHON "${_python}")
    endif()
    get_property(_python GLOBAL PROPERTY CORONA_SPIRV_PYTHON)
    set(_spirv_python "${_python}" PARENT_SCOPE)
    set(_spirv_slangc "${_slangc}" PARENT_SCOPE)
endfunction()

# corona_compile_spirv(target NAME symbol SOURCE file LANGUAGE glsl|slang|hlsl
#   STAGE compute|vertex|fragment ENTRY function PROFILE spirv_1_5
#   [INCLUDE_DIRS dir...] [LAYOUT expected.json] [VALIDATE])
# Include "corona_spirv/symbol.hpp" in a private source file and use
# Corona::Spirv::symbol. A utility target can also compile stages without C++.
function(corona_compile_spirv target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "VALIDATE"
        "NAME;SOURCE;LANGUAGE;STAGE;ENTRY;PROFILE;LAYOUT" "INCLUDE_DIRS")
    if(NOT TARGET "${target}" OR arg_UNPARSED_ARGUMENTS OR arg_KEYWORDS_MISSING_VALUES)
        message(FATAL_ERROR "corona_compile_spirv: invalid target or arguments: ${target} ${arg_UNPARSED_ARGUMENTS} ${arg_KEYWORDS_MISSING_VALUES}")
    endif()
    foreach(_key NAME SOURCE LANGUAGE STAGE ENTRY PROFILE)
        if(NOT DEFINED arg_${_key})
            message(FATAL_ERROR "corona_compile_spirv(${target}): missing ${_key}")
        endif()
    endforeach()
    if(NOT arg_NAME MATCHES "^[A-Za-z][A-Za-z0-9_]*$"
            OR NOT arg_ENTRY MATCHES "^[A-Za-z_][A-Za-z0-9_]*$"
            OR NOT arg_LANGUAGE MATCHES "^(glsl|slang|hlsl)$"
            OR NOT arg_STAGE MATCHES "^(compute|vertex|fragment)$"
            OR NOT arg_PROFILE MATCHES "^spirv_1_[0-6]$")
        message(FATAL_ERROR "corona_compile_spirv(${target}): invalid name, entry, language, stage or profile for ${arg_SOURCE}")
    endif()
    get_property(_names TARGET "${target}" PROPERTY CORONA_SPIRV_NAMES)
    if(arg_NAME IN_LIST _names)
        message(FATAL_ERROR "corona_compile_spirv(${target}): duplicate NAME ${arg_NAME}")
    endif()
    cmake_path(ABSOLUTE_PATH arg_SOURCE NORMALIZE OUTPUT_VARIABLE _source)
    if(NOT EXISTS "${_source}" OR IS_DIRECTORY "${_source}")
        message(FATAL_ERROR "corona_compile_spirv: missing source ${_source}")
    endif()

    _corona_spirv_host()
    get_filename_component(_repo "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../.." ABSOLUTE)
    get_property(_runtime GLOBAL PROPERTY CORONA_HOST_SLANG_RUNTIME)
    set(_script "${_repo}/build_tools/spirv.py")
    set(_grammar "${_repo}/third_party/spirv-headers/include/spirv/unified1/spirv.core.grammar.json")
    set(_root "${CMAKE_CURRENT_BINARY_DIR}/spirv/${target}/$<CONFIG>")
    set(_output "${_root}/corona_spirv/${arg_NAME}")
    set(_outputs "${_output}.spv" "${_output}.hpp" "${_output}.json")
    set(_deps "${_script}" "${_grammar}" "${_spirv_slangc}" ${_runtime}
        "${_repo}/build_tools/binary_dependencies.py")
    set(_args)
    foreach(_dir IN LISTS arg_INCLUDE_DIRS)
        cmake_path(ABSOLUTE_PATH _dir NORMALIZE)
        list(APPEND _args --include "${_dir}")
    endforeach()
    if(DEFINED arg_LAYOUT)
        cmake_path(ABSOLUTE_PATH arg_LAYOUT NORMALIZE)
        list(APPEND _args --layout "${arg_LAYOUT}")
        list(APPEND _deps "${arg_LAYOUT}")
    endif()
    if(arg_VALIDATE OR CORONA_SPIRV_VALIDATE)
        find_program(CORONA_SPIRV_VAL spirv-val HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin"
            NO_CMAKE_FIND_ROOT_PATH REQUIRED)
        find_program(CORONA_SPIRV_DIS spirv-dis HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin"
            NO_CMAKE_FIND_ROOT_PATH REQUIRED)
        list(APPEND _args --validator "${CORONA_SPIRV_VAL}" --disassembler "${CORONA_SPIRV_DIS}")
        list(APPEND _deps "${CORONA_SPIRV_VAL}" "${CORONA_SPIRV_DIS}")
        list(APPEND _outputs "${_output}.spvasm")
    endif()

    add_custom_command(OUTPUT ${_outputs}
        COMMAND "${_spirv_python}" -B "${_script}" --slangc "${_spirv_slangc}"
            --source "${_source}" --output "${_output}" --grammar "${_grammar}"
            --language "${arg_LANGUAGE}" --stage "${arg_STAGE}" --entry "${arg_ENTRY}"
            --profile "${arg_PROFILE}" ${_args}
        DEPENDS "${_source}" ${_deps}
        DEPFILE "${_output}.d"
        DEPENDS_EXPLICIT_ONLY
        COMMENT "Compiling ${arg_STAGE} shader ${_source} for ${target}"
        VERBATIM)
    get_target_property(_type "${target}" TYPE)
    if(_type STREQUAL "UTILITY")
        add_custom_target("${target}-spirv-${arg_NAME}" DEPENDS ${_outputs})
        add_dependencies("${target}" "${target}-spirv-${arg_NAME}")
    else()
        target_sources("${target}" PRIVATE "${_output}.hpp")
        if(NOT _names)
            target_include_directories("${target}" PRIVATE "${_root}")
        endif()
    endif()
    set_property(TARGET "${target}" APPEND PROPERTY CORONA_SPIRV_NAMES "${arg_NAME}")
    set_property(TARGET "${target}" PROPERTY CORONA_SPIRV_COMPILER "${_spirv_slangc}")
    set_property(TARGET "${target}" PROPERTY CORONA_SPIRV_OUTPUT_DIR "${_root}/corona_spirv")
endfunction()
