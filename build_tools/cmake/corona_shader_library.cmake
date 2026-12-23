include_guard(GLOBAL)

# Register a resource-free Slang function library on its single implementation
# target. Other targets should consume the owner's C++ wrappers, never the proxy.
function(corona_shader_library target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "BASE_DIR;FILE;ALIAS" "")
    if(arg_UNPARSED_ARGUMENTS OR arg_KEYWORDS_MISSING_VALUES OR NOT DEFINED arg_FILE OR NOT DEFINED arg_ALIAS)
        message(FATAL_ERROR "Expected corona_shader_library(target [BASE_DIR dir] FILE path ALIAS identifier)")
    endif()
    if(NOT arg_BASE_DIR)
        set(arg_BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    cmake_path(ABSOLUTE_PATH arg_BASE_DIR NORMALIZE)
    file(REAL_PATH "${arg_FILE}" source BASE_DIRECTORY "${arg_BASE_DIR}")
    if(CMAKE_HOST_WIN32)
        string(TOLOWER "${source}" source)
    endif()
    string(SHA256 key "${source}")
    foreach(id "source_${key}" "alias_${arg_ALIAS}")
        get_property(owner GLOBAL PROPERTY "CORONA_SHADER_LIBRARY_${id}")
        if(DEFINED owner)
            message(FATAL_ERROR "Shader library '${arg_FILE}' (alias '${arg_ALIAS}') already owned by ${owner}")
        endif()
        set_property(GLOBAL PROPERTY "CORONA_SHADER_LIBRARY_${id}" "${target}")
    endforeach()

    ocarina_shader_library("${target}" BASE_DIR "${arg_BASE_DIR}" ALIAS "${arg_ALIAS}" FILES "${arg_FILE}")

    # Upstream tracks nested includes via DEPFILE and depends on the generator.
    # Also invalidate embedded IR when a package replaces the runtime without
    # changing the generator's timestamp (including switching back to an older SDK).
    get_target_property(headers "${target}" OCARINA_SHADER_LIBRARY_HEADERS)
    list(GET headers -1 header)
    set(inputs "${Horizon_DIR}/HorizonConfig.cmake" "${Horizon_DIR}/OcarinaShaderLibrary.cmake")
    get_filename_component(stamp "${Horizon_DIR}/../../../../stamp.json" ABSOLUTE)
    if(EXISTS "${stamp}")
        list(APPEND inputs "${stamp}")
    endif()
    set(identity "${Horizon_DIR}\n")
    foreach(input IN LISTS inputs)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
        file(SHA256 "${input}" digest)
        string(APPEND identity "${digest}\n")
    endforeach()
    set(fingerprint "${CMAKE_CURRENT_BINARY_DIR}/ocarina_shader_library/sdk.txt")
    file(CONFIGURE OUTPUT "${fingerprint}" CONTENT "@identity@" @ONLY)
    add_custom_command(OUTPUT "${header}" APPEND DEPENDS "${fingerprint}")
endfunction()

# Recompile the wrapper and embedded IR in the patch. The remaining objects
# may still come from a static link snapshot, but the two implementations must
# win over their archived versions. Keep one generator and its nested DEPFILE.
# Call from the directory that registered the owner's shader library.
function(corona_hotfix_shader_library patch owner)
    get_target_property(root "${owner}" OCARINA_SHADER_LIBRARY_INCLUDE_DIR)
    get_target_property(headers "${owner}" OCARINA_SHADER_LIBRARY_HEADERS)
    get_target_property(sources "${owner}" SOURCES)
    if(NOT root OR NOT headers)
        message(FATAL_ERROR "${owner} has no Ocarina shader library to patch")
    endif()
    list(TRANSFORM headers REPLACE "[.]hpp$" ".cpp" OUTPUT_VARIABLE proxies)
    foreach(proxy IN LISTS proxies)
        if(NOT proxy IN_LIST sources)
            message(FATAL_ERROR "Missing generated shader implementation on ${owner}: ${proxy}")
        endif()
    endforeach()
    target_include_directories("${patch}" BEFORE PRIVATE "${root}")
    target_sources("${patch}" PRIVATE ${ARGN} ${proxies})
    # A unity object combining the old wrapper with other required symbols
    # would force the linker to extract both versions from a static archive.
    set_source_files_properties(${ARGN} ${proxies} PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)
endfunction()
