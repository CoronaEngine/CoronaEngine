include_guard(GLOBAL)

macro(corona_add_horizon_workspace)
    string(TOLOWER "${CORONA_DEV_CONFIGURATION}" _corona_horizon_configuration)
    if(DEFINED CORONA_HORIZON_PACKAGE_DIR AND NOT CORONA_HORIZON_PACKAGE_DIR STREQUAL "")
        set(_corona_horizon_package "${CORONA_HORIZON_PACKAGE_DIR}")
    else()
        set(_corona_horizon_package
            "${CMAKE_SOURCE_DIR}/.workspace/horizon-package/${_corona_horizon_configuration}/prefix")
    endif()
    if(NOT EXISTS "${_corona_horizon_package}/lib/cmake/Horizon/HorizonConfig.cmake")
        message(FATAL_ERROR
            "Horizon CMake package was not prepared at ${_corona_horizon_package}. "
            "Run 'python build_tools/dev.py install' or configure through the project "
            "bootstrap so the pinned Horizon package is built and installed first.")
    endif()

    # The parent consumes only the namespaced package targets. Horizon is
    # built and installed as its own CMake project (see build_tools/horizon_package.py);
    # it is no longer added to this project through add_subdirectory().
    find_package(Horizon CONFIG REQUIRED
        PATHS "${_corona_horizon_package}"
        NO_DEFAULT_PATH)

    foreach(_required_target IN ITEMS
            Horizon::Horizon
            Horizon::Helicon
            Horizon::logging
            Horizon::ocarina
            Horizon::ocarina-core
            Horizon::ocarina-native
            Horizon::ocarina-include
            Horizon::ocarina-ast
            Horizon::ocarina-math
            Horizon::ocarina-dsl
            Horizon::ocarina-generator
            Horizon::hotfix-runtime-api)
        if(NOT TARGET "${_required_target}")
            message(FATAL_ERROR
                "Horizon package at ${_corona_horizon_package} is missing required target "
                "'${_required_target}'. Rebuild the package with Ocarina and tools enabled.")
        endif()
    endforeach()

    include(corona_gpu_runtime)
    corona_configure_gpu_runtime()
    include(corona_hotfix)
    corona_configure_hotfix_runtime()
endmacro()
