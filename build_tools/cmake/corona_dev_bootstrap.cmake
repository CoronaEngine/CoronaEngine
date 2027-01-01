function(corona_watch_source_workspace worktree)
    find_program(_corona_workspace_git NAMES git NO_CACHE REQUIRED)
    execute_process(
        COMMAND "${_corona_workspace_git}" -C "${worktree}" symbolic-ref --quiet HEAD
        OUTPUT_VARIABLE _ref OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _ref_result ERROR_QUIET)
    set(_git_names HEAD packed-refs)
    if(_ref_result EQUAL 0)
        list(APPEND _git_names "${_ref}")
    elseif(NOT _ref_result EQUAL 1)
        message(FATAL_ERROR "Cannot inspect Git HEAD at ${worktree}")
    endif()

    # Ask Git for paths so linked worktrees and packed refs work too. A .git
    # file can itself change when a linked worktree is moved or replaced.
    set(_paths "${worktree}/.git")
    foreach(_name IN LISTS _git_names)
        execute_process(
            COMMAND "${_corona_workspace_git}" -C "${worktree}"
                    rev-parse --path-format=absolute --git-path "${_name}"
            OUTPUT_VARIABLE _path OUTPUT_STRIP_TRAILING_WHITESPACE
            COMMAND_ERROR_IS_FATAL ANY)
        list(APPEND _paths "${_path}")
    endforeach()
    # GLOB detects creation/removal (including packed -> loose refs); the
    # directory property detects content changes. No version stamp is needed.
    file(GLOB _git_inputs CONFIGURE_DEPENDS LIST_DIRECTORIES false ${_paths})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_git_inputs})
endfunction()

# Included at file scope, not inside the function: corona_venv.cmake defines the
# minimum CPython version, and a function-local definition would
# disappear before corona_python.cmake runs in the directory scope. Included by
# path so this module also works for callers that do not set CMAKE_MODULE_PATH.
include("${CMAKE_CURRENT_LIST_DIR}/corona_venv.cmake")

function(corona_dev_bootstrap)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${CORONA_BUILD_TOOLS_DIR}/git_submodules.py"
        "${CORONA_BUILD_TOOLS_DIR}/binary_dependencies.py"
        "${CORONA_BUILD_TOOLS_DIR}/build_environment.py"
        "${CORONA_BUILD_TOOLS_DIR}/cmake/corona_third_party.cmake"
        "${CORONA_BUILD_TOOLS_DIR}/cmake/corona_ffmpeg.cmake"
        "${CORONA_BUILD_TOOLS_DIR}/dev.py"
        "${CORONA_BUILD_TOOLS_DIR}/git_tool.py"
        "${CORONA_BUILD_TOOLS_DIR}/ninja_tool.py"
        "${CORONA_BUILD_TOOLS_DIR}/tooling.py"
        "${CORONA_BUILD_TOOLS_DIR}/requirements-build.txt"
        "${CORONA_BUILD_TOOLS_DIR}/file_lock.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/.gitmodules")
    if(NOT DEFINED CORONA_DEV_CONFIGURATION OR CORONA_DEV_CONFIGURATION STREQUAL "")
        set(CORONA_DEV_CONFIGURATION "RelWithDebInfo" CACHE STRING "CoronaEngine developer configuration")
    endif()
    if(NOT DEFINED CORONA_DEV_TARGET_FAMILY OR CORONA_DEV_TARGET_FAMILY STREQUAL "")
        set(CORONA_DEV_TARGET_FAMILY "examples" CACHE STRING "CoronaEngine developer target family")
    endif()

    set_property(CACHE CORONA_DEV_CONFIGURATION PROPERTY STRINGS
        Debug Release RelWithDebInfo MinSizeRel)
    set(_corona_configurations Debug Release RelWithDebInfo MinSizeRel)
    list(FIND _corona_configurations "${CORONA_DEV_CONFIGURATION}" _corona_configuration_index)
    if(_corona_configuration_index EQUAL -1)
        message(FATAL_ERROR
            "Unsupported CORONA_DEV_CONFIGURATION='${CORONA_DEV_CONFIGURATION}'. "
            "Expected one of: ${_corona_configurations}")
    endif()

    set_property(CACHE CORONA_DEV_TARGET_FAMILY PROPERTY STRINGS
        core examples tests vision vision-tests)
    set(_corona_target_families core examples tests vision vision-tests)
    list(FIND _corona_target_families "${CORONA_DEV_TARGET_FAMILY}" _corona_target_family_index)
    if(_corona_target_family_index EQUAL -1)
        message(FATAL_ERROR
            "Unsupported CORONA_DEV_TARGET_FAMILY='${CORONA_DEV_TARGET_FAMILY}'. "
            "Expected one of: ${_corona_target_families}")
    endif()

    # The old Conan bootstrap passed these switches as package options. Apply
    # the same target-family policy directly now that dependencies are in-tree.
    if(CORONA_DEV_TARGET_FAMILY STREQUAL "examples")
        set(_corona_build_examples ON)
        set(_corona_build_testing OFF)
        set(_corona_build_vision_tests OFF)
    elseif(CORONA_DEV_TARGET_FAMILY STREQUAL "tests")
        set(_corona_build_examples OFF)
        set(_corona_build_testing ON)
        set(_corona_build_vision_tests OFF)
    elseif(CORONA_DEV_TARGET_FAMILY STREQUAL "vision-tests")
        set(_corona_build_examples OFF)
        set(_corona_build_testing ON)
        set(_corona_build_vision_tests ON)
    else()
        set(_corona_build_examples OFF)
        set(_corona_build_testing OFF)
        set(_corona_build_vision_tests OFF)
    endif()
    set(BUILD_CORONA_EXAMPLES ${_corona_build_examples} CACHE BOOL
        "Build the CoronaEngine host application" FORCE)
    set(BUILD_CORONA_TESTING ${_corona_build_testing} CACHE BOOL
        "Build the Corona test suite" FORCE)
    set(VISION_BUILD_TESTS ${_corona_build_vision_tests} CACHE BOOL
        "Build Vision test executables" FORCE)

    string(TOLOWER "${CORONA_DEV_CONFIGURATION}" _corona_configuration_slug)
    set(_corona_build_environment
        "${CMAKE_CURRENT_SOURCE_DIR}/build/${CORONA_DEV_TARGET_FAMILY}/${_corona_configuration_slug}/generators/dev_build_environment.cmake")
    if(NOT DEFINED ENV{CORONA_DEV_BOOTSTRAP_ACTIVE})
        # Create the project virtual environment and keep
        # build_tools/requirements-build.txt installed in it, then align Git
        # submodules and fetch the pinned binary SDKs.
        corona_ensure_dev_venv("${CMAKE_CURRENT_SOURCE_DIR}" _corona_dev_python)

        message(STATUS "Running CoronaEngine dependency bootstrap...")
        # Plugin options are cache entries already, even before project().
        set(_plugin_root "${CMAKE_CURRENT_SOURCE_DIR}/plugins")
        if(DEFINED CORONA_PLUGIN_ROOT)
            get_filename_component(_plugin_root "${CORONA_PLUGIN_ROOT}" ABSOLUTE)
        endif()
        file(GLOB _plugin_manifests "${_plugin_root}/*/plugin.json")
        set(_disabled)
        foreach(_manifest IN LISTS _plugin_manifests)
            get_filename_component(_directory "${_manifest}" DIRECTORY)
            get_filename_component(_name "${_directory}" NAME)
            string(TOUPPER "${_name}" _id)
            if(DEFINED CORONA_ENABLE_${_id} AND NOT CORONA_ENABLE_${_id})
                list(APPEND _disabled "${_id}")
            endif()
        endforeach()
        list(JOIN _disabled "," _disabled)
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E env "CORONA_PLUGIN_ROOT=${_plugin_root}" "CORONA_DISABLED_PLUGINS=${_disabled}"
                    "${_corona_dev_python}" "${CORONA_BUILD_TOOLS_DIR}/dev.py" _bootstrap
                    --configuration "${CORONA_DEV_CONFIGURATION}"
                    --target-family "${CORONA_DEV_TARGET_FAMILY}"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            RESULT_VARIABLE _corona_bootstrap_result
            COMMAND_ECHO STDOUT
        )
        if(NOT _corona_bootstrap_result EQUAL 0)
            message(FATAL_ERROR
                "CoronaEngine dependency bootstrap failed (exit code ${_corona_bootstrap_result}).")
        endif()
    endif()
    if(NOT EXISTS "${_corona_build_environment}")
        message(FATAL_ERROR "CoronaEngine build environment was not generated: ${_corona_build_environment}")
    endif()
    include("${_corona_build_environment}")
    # Bootstrap (or dev.py before invoking CMake) has initialized and updated the
    # submodules to their gitlinked commits, leaving local changes to Git's
    # checkout protection. Register the superproject and submodule Git paths
    # before any source subdirectories are read: a gitlink update changes the
    # superproject refs, and a submodule checkout changes HEAD/refs/packed-refs.
    corona_watch_source_workspace("${CMAKE_CURRENT_SOURCE_DIR}")
    foreach(_workspace IN ITEMS Horizon CoronaEditor)
        corona_watch_source_workspace("${CMAKE_CURRENT_SOURCE_DIR}/${_workspace}")
    endforeach()
    file(GLOB _corona_third_party_workspaces LIST_DIRECTORIES true CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/*")
    foreach(_workspace IN LISTS _corona_third_party_workspaces)
        if(EXISTS "${_workspace}/.git")
            corona_watch_source_workspace("${_workspace}")
        endif()
    endforeach()
    include(corona_ninja)
    corona_configure_ninja()

    # Pin the directory to its provisioned configuration so a bare
    # `cmake --build <dir>` is correct and a mismatched --config fails loudly.
    if(CMAKE_GENERATOR MATCHES "Multi-Config|Visual Studio|Xcode")
        set(CMAKE_CONFIGURATION_TYPES "${CORONA_DEV_CONFIGURATION}" CACHE STRING
            "CoronaEngine configuration provisioned for this build directory" FORCE)
        set(CMAKE_DEFAULT_BUILD_TYPE "${CORONA_DEV_CONFIGURATION}" CACHE STRING
            "Configuration built when --config is omitted" FORCE)
    else()
        set(CMAKE_BUILD_TYPE "${CORONA_DEV_CONFIGURATION}" CACHE STRING
            "CoronaEngine build type provisioned for this build directory" FORCE)
    endif()
    set(CMAKE_TRY_COMPILE_CONFIGURATION "${CORONA_DEV_CONFIGURATION}" CACHE STRING
        "Configuration used for try_compile checks" FORCE)
endfunction()
