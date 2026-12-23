# ==============================================================================
# corona_editor_package.cmake
#
# Installs the editor/engine runtime distribution through CMake install rules.
# The build tree already deploys the complete runtime next to corona_engine.exe
# (DLLs, CEF payload, Python runtime, editor frontend, assets). Instead of
# re-listing every runtime item here, the install-time script collects that
# deployed directory with the same whitelist the former Python packager used.
#
# The install component is `corona-editor`; CPack's `package-editor` target
# turns the installed tree into the distribution ZIP.
# ==============================================================================

include_guard(GLOBAL)

set(CORONA_EDITOR_PYTHON_BRIDGE_FILE "" CACHE FILEPATH
    "Explicit corona_python_bridge.dll to include instead of the current build's bridge")

function(corona_editor_git_revision out_var)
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

# Call after the corona_engine target exists. Adds the `corona-editor` install
# component; the actual file selection happens at install time.
function(corona_install_editor_package)
    if(NOT TARGET corona_engine)
        return()
    endif()

    corona_editor_git_revision(_corona_revision)

    install(CODE "
        set(CORONA_EDITOR_BUILD_OUTPUT \"$<TARGET_FILE_DIR:corona_engine>\")
        set(CORONA_EDITOR_CONFIG \"$<CONFIG>\")
        set(CORONA_EDITOR_VERSION \"${PROJECT_VERSION}\")
        set(CORONA_EDITOR_REVISION \"${_corona_revision}\")
        set(CORONA_EDITOR_SOURCE_DIR \"${PROJECT_SOURCE_DIR}\")
        set(CORONA_EDITOR_BINARY_DIR \"${CMAKE_BINARY_DIR}\")
        set(CORONA_EDITOR_PACKAGE_KEEP_ALL_LOCALES \"${CORONA_EDITOR_PACKAGE_KEEP_ALL_LOCALES}\")
        set(CORONA_EDITOR_PACKAGE_PYTHON_BRIDGE \"${CORONA_EDITOR_PACKAGE_PYTHON_BRIDGE}\")
        set(CORONA_EDITOR_PYTHON_BRIDGE_FILE \"${CORONA_EDITOR_PYTHON_BRIDGE_FILE}\")
        set(CORONA_EDITOR_SDK_SHARED \"${CORONA_SDK_SHARED}\")
        set(CORONA_EDITOR_TEMPLATE_DIR \"${CORONA_BUILD_TOOLS_DIR}/packaging/editor\")
        set(CORONA_ENABLE_PYTHON ${CORONA_ENABLE_PYTHON})
        set(CORONA_BUILD_TOOLS_DIR \"${CORONA_BUILD_TOOLS_DIR}\")
        include(\"${CORONA_BUILD_TOOLS_DIR}/cmake/corona_editor_install.cmake\")
    " COMPONENT corona-editor)
endfunction()
