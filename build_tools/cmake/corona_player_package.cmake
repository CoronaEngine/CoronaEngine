# ==============================================================================
# corona_player_package.cmake
#
# Registers the Player Runtime install component. This is the engine-side
# product that game export consumes; it intentionally excludes the editor
# frontend and editor Python services.
# ==============================================================================

include_guard(GLOBAL)

function(corona_player_git_revision out_var)
    set(_revision "unknown")
    find_package(Git QUIET)
    if(GIT_EXECUTABLE)
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" -C "${PROJECT_SOURCE_DIR}" rev-parse --short=8 HEAD
            OUTPUT_VARIABLE _sha
            ERROR_QUIET
            RESULT_VARIABLE _rev_result
            OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(_rev_result EQUAL 0 AND _sha)
            execute_process(
                COMMAND "${GIT_EXECUTABLE}" -C "${PROJECT_SOURCE_DIR}" status --porcelain --untracked-files=no
                OUTPUT_VARIABLE _status
                ERROR_QUIET
                RESULT_VARIABLE _status_result)
            set(_revision "${_sha}")
            if(_status_result EQUAL 0 AND NOT _status STREQUAL "")
                string(APPEND _revision "-dirty")
            endif()
        endif()
    endif()
    set(${out_var} "${_revision}" PARENT_SCOPE)
endfunction()

function(corona_install_player_package)
    if(NOT TARGET corona_engine)
        return()
    endif()

    corona_player_git_revision(_corona_revision)
    corona_install_native_engine_runtime(corona-player)

    install(CODE "
        set(CORONA_PLAYER_BUILD_OUTPUT \"$<TARGET_FILE_DIR:corona_engine>\")
        set(CORONA_PLAYER_CONFIG \"$<CONFIG>\")
        set(CORONA_PLAYER_VERSION \"${PROJECT_VERSION}\")
        set(CORONA_PLAYER_REVISION \"${_corona_revision}\")
        set(CORONA_PLAYER_PLATFORM \"${CORONA_PACKAGE_PLATFORM}\")
        set(CORONA_PLAYER_EXECUTABLE \"corona_engine${CMAKE_EXECUTABLE_SUFFIX}\")
        set(CORONA_PLAYER_TEMPLATE_DIR \"${CORONA_BUILD_TOOLS_DIR}/packaging/player\")
        set(CORONA_PLAYER_PYTHON_SOURCE_DIR \"${PROJECT_SOURCE_DIR}/embedded_python\")
        set(CORONA_ENABLE_PYTHON \"${CORONA_ENABLE_PYTHON}\")
        set(CORONA_DIRECTL_RUNTIME_FILES \"${CORONA_DIRECTL_RUNTIME_FILES}\")
        set(CORONA_BUILD_TOOLS_DIR \"${CORONA_BUILD_TOOLS_DIR}\")
        include(\"${CORONA_BUILD_TOOLS_DIR}/cmake/corona_player_install.cmake\")
    " COMPONENT corona-player)
endfunction()
