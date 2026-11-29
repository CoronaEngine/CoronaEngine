# ==============================================================================
# corona_nodejs.cmake
#
# The editor's frontend is built with a pinned Node.js. The build used to get it
# from Conda; it now downloads the official Node distribution for the host
# platform into the git-ignored workspace cache and reuses it across presets.
# ==============================================================================

include_guard(GLOBAL)

function(corona_configure_nodejs)
    if(NOT BUILD_CORONA_EDITOR)
        return()
    endif()
    if(NOT Python_EXECUTABLE)
        message(FATAL_ERROR "[Node.js] Configure the project's Python first.")
    endif()

    # A host with restricted egress can point the build at a Node it already trusts
    # instead of downloading one; everything else provisions the pinned version.
    # corona_local.cmake is where a machine records that without exporting anything.
    if(DEFINED CORONA_NODE_DIR AND NOT "${CORONA_NODE_DIR}" STREQUAL "")
        # Plain names, not $<IF:...>: EXISTS is evaluated while configuring and never
        # expands a generator expression, so a generator expression here matched
        # nothing on Linux and only worked on Windows through the node.exe check.
        if(WIN32)
            set(_node_candidates "node.exe" "bin/node.exe")
        else()
            set(_node_candidates "node" "bin/node")
        endif()
        set(_node_found FALSE)
        foreach(_node_candidate IN LISTS _node_candidates)
            if(EXISTS "${CORONA_NODE_DIR}/${_node_candidate}")
                set(_node_found TRUE)
                break()
            endif()
        endforeach()
        if(NOT _node_found)
            message(FATAL_ERROR
                "[Node.js] CORONA_NODE_DIR='${CORONA_NODE_DIR}' does not contain a Node.js "
                "executable (looked for: ${_node_candidates}). Point it at an unpacked "
                "Node 22.19.0 distribution.")
        endif()
        message(STATUS "[Node.js] Using CORONA_NODE_DIR: ${CORONA_NODE_DIR}")
        return()
    endif()

    set(_node_script "${CORONA_BUILD_SCRIPTS_DIR}/ensure_nodejs.py")
    set(_node_cache "${PROJECT_SOURCE_DIR}/.workspace/cache/tools")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_node_script}")

    message(STATUS "[Node.js] Checking the editor toolchain in ${_node_cache}")
    execute_process(
        COMMAND "${Python_EXECUTABLE}" "${_node_script}" --cache-dir "${_node_cache}"
        OUTPUT_VARIABLE _node_json
        RESULT_VARIABLE _node_result
    )
    if(NOT _node_result EQUAL 0)
        message(FATAL_ERROR
            "[Node.js] Automatic setup failed; see the checker output above.\n"
            "  The editor frontend needs Node 22.19.0. If this host cannot download it,\n"
            "  unpack the official distribution yourself and configure with\n"
            "  -DCORONA_NODE_DIR=<unpacked node directory>.")
    endif()

    string(JSON _node_dir ERROR_VARIABLE _node_json_error GET "${_node_json}" node_dir)
    if(_node_json_error OR NOT IS_DIRECTORY "${_node_dir}")
        message(FATAL_ERROR "[Node.js] Invalid checker result: ${_node_json}")
    endif()

    # Re-resolved on every configure so switching platforms or clearing the cache
    # cannot leave a stale path behind.
    set(CORONA_NODE_DIR "${_node_dir}" CACHE INTERNAL "Editor Node.js directory" FORCE)
    message(STATUS "[Node.js] Editor toolchain: ${CORONA_NODE_DIR}")
endfunction()

corona_configure_nodejs()
