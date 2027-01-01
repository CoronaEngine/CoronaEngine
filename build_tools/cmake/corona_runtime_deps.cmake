# Copy runtime dependencies declared by each target.
include_guard(GLOBAL)

function(corona_copy_runtime_files source_target target_name)
    if(NOT WIN32)
        return()
    endif()

    if(NOT TARGET ${target_name})
        message(FATAL_ERROR "corona_copy_runtime_files: target '${target_name}' does not exist")
    endif()

    if(NOT TARGET ${source_target})
        message(WARNING "corona_copy_runtime_files: dependency target '${source_target}' does not exist; skipping")
        return()
    endif()

    get_target_property(_corona_runtime_target_type ${source_target} TYPE)

    if(_corona_runtime_target_type STREQUAL "STATIC_LIBRARY"
       OR _corona_runtime_target_type STREQUAL "INTERFACE_LIBRARY"
       OR _corona_runtime_target_type STREQUAL "OBJECT_LIBRARY"
       OR _corona_runtime_target_type STREQUAL "UTILITY")
        return()
    endif()

    add_custom_command(
        TARGET ${target_name}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:${source_target}>"
            "$<TARGET_FILE_DIR:${target_name}>"
        COMMENT "[Corona:RuntimeDeps] Copy runtime target ${source_target} -> ${target_name}"
        VERBATIM
    )
endfunction()

function(corona_install_runtime_deps target_name)
    get_target_property(_CORONA_DEPS ${target_name} INTERFACE_CORONA_RUNTIME_DEPS)
    if(NOT _CORONA_DEPS)
        return()
    endif()

    set(_CORONA_DESTINATION_DIR "$<TARGET_FILE_DIR:${target_name}>")

    set(_CORONA_PY_COPY "${CORONA_BUILD_SCRIPTS_DIR}/copy_files.py")

    if(EXISTS "${_CORONA_PY_COPY}" AND DEFINED Python_EXECUTABLE)
        set(_CORONA_DEPS_DIR "${CMAKE_BINARY_DIR}/runtime_deps")
        file(MAKE_DIRECTORY "${_CORONA_DEPS_DIR}")
        string(MD5 _corona_target_hash "${target_name}")
        set(_CORONA_DEPS_LIST "${_CORONA_DEPS_DIR}/${_corona_target_hash}.txt")
        file(WRITE "${_CORONA_DEPS_LIST}" "")

        foreach(_corona_dep_file IN LISTS _CORONA_DEPS)
            file(APPEND "${_CORONA_DEPS_LIST}" "${_corona_dep_file}\n")
        endforeach()

        add_custom_command(
            TARGET      ${target_name}
            POST_BUILD
            COMMAND     "${Python_EXECUTABLE}" "${_CORONA_PY_COPY}" --dest "${_CORONA_DESTINATION_DIR}" --list "${_CORONA_DEPS_LIST}"
            COMMENT     "[Corona:RuntimeDeps] Copy Corona runtime dependencies to target directory -> ${target_name}"
            VERBATIM
        )
    else()
        if(NOT EXISTS "${_CORONA_PY_COPY}")
            message(STATUS "[Corona:RuntimeDeps] Python copy script not found; falling back to copy_if_different")
        else()
            message(STATUS "[Corona:RuntimeDeps] Python not available; falling back to copy_if_different")
        endif()

        add_custom_command(
            TARGET      ${target_name}
            POST_BUILD
            COMMAND     ${CMAKE_COMMAND} -E copy_if_different ${_CORONA_DEPS} "${_CORONA_DESTINATION_DIR}"
            COMMENT     "[Corona:RuntimeDeps] Copy runtime deps (fallback) -> ${target_name}"
            VERBATIM
        )
    endif()
endfunction()

# Copy the shared libraries this executable actually links, including imported SHARED
# targets that arrive through a private link chain (FFmpeg, the Vulkan loader).
# corona_install_runtime_deps copies the engine-owned dependency list, which does not
# include every pinned-SDK-provided DLL; this closes that gap without hard-coded paths.
function(corona_copy_target_runtime_dlls target_name)
    if(NOT WIN32)
        return()
    endif()
    if(NOT TARGET ${target_name})
        message(FATAL_ERROR "corona_copy_target_runtime_dlls: target '${target_name}' does not exist")
    endif()

    add_custom_command(
        TARGET ${target_name}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target_name}>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_RUNTIME_DLLS:${target_name}>"
            "$<TARGET_FILE_DIR:${target_name}>"
        COMMAND_EXPAND_LISTS
        COMMENT "[Corona:RuntimeDeps] Copy shared runtime DLLs -> ${target_name}"
        VERBATIM)
endfunction()
