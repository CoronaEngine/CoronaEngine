include_guard(GLOBAL)

function(corona_add_horizon_workspace)
    set(_corona_horizon_source "${CMAKE_SOURCE_DIR}/Horizon")
    if(NOT EXISTS "${_corona_horizon_source}/CMakeLists.txt")
        message(FATAL_ERROR
            "Horizon workspace was not prepared at ${_corona_horizon_source}. "
            "Run 'git submodule update --init --recursive --depth 1' or "
            "'python build_tools/dev.py configure'.")
    endif()

    set(HORIZON_BUILD_TOOLS ON CACHE BOOL "" FORCE)
    set(HORIZON_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(HORIZON_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(HORIZON_BUILD_OCARINA_TESTS OFF CACHE BOOL "" FORCE)
    set(HORIZON_BUILD_OCARINA ON CACHE BOOL "" FORCE)

    # Horizon's CMake modules normally find dependencies through Conan's
    # CMakeDeps packages. In CoronaEngine they are in-tree targets, so resolve
    # Horizon's include() calls through the compatibility modules first.
    list(PREPEND CMAKE_MODULE_PATH "${CORONA_BUILD_TOOLS_DIR}/cmake/horizon_compat")
    add_subdirectory(
        "${_corona_horizon_source}"
        "${CMAKE_BINARY_DIR}/workspace/horizon")
    include(corona_hotfix)
    corona_configure_hotfix_runtime("${_corona_horizon_source}")

endfunction()
