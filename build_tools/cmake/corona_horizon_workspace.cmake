include_guard(GLOBAL)

macro(corona_add_horizon_workspace)
    string(TOLOWER "${CORONA_DEV_CONFIGURATION}" _corona_horizon_configuration)
    if(DEFINED CORONA_HORIZON_PACKAGE_DIR AND NOT CORONA_HORIZON_PACKAGE_DIR STREQUAL "")
        set(_corona_horizon_package "${CORONA_HORIZON_PACKAGE_DIR}")
    else()
        set(_corona_horizon_package
            "${CMAKE_SOURCE_DIR}/.workspace/horizon-package/${_corona_horizon_configuration}/prefix")
    endif()
    set(_corona_horizon_config_dir "${_corona_horizon_package}/lib/cmake/Horizon")
    if(NOT EXISTS "${_corona_horizon_config_dir}/HorizonConfig.cmake")
        message(FATAL_ERROR
            "Horizon CMake package was not prepared at ${_corona_horizon_package}. "
            "Run 'python build_tools/dev.py install' or configure through the project "
            "bootstrap so the pinned Horizon package is built and installed first.")
    endif()

    # find_package reuses a cached Horizon_DIR even with NO_DEFAULT_PATH.
    # Keep it aligned with the prepared prefix when switching packages.
    set(Horizon_DIR "${_corona_horizon_config_dir}" CACHE PATH "CoronaEngine Horizon package" FORCE)
    find_package(Horizon CONFIG REQUIRED
        PATHS "${_corona_horizon_package}"
        NO_DEFAULT_PATH)

    foreach(_required_target IN ITEMS
            Horizon::Horizon
            Horizon::logging
            Horizon::ocarina
            Horizon::ocarina_shader_header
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
                "'${_required_target}'. Rebuild with HORIZON_BUILD_OCARINA=ON and HORIZON_INSTALL_PACKAGE=ON.")
        endif()
    endforeach()
    foreach(_required_command IN ITEMS ocarina_shader_library horizon_install_runtime_deps
            horizon_copy_runtime_dependencies horizon_install_vulkan_runtime)
        if(NOT COMMAND ${_required_command})
            message(FATAL_ERROR
                "Horizon package at ${_corona_horizon_package} is missing required command "
                "'${_required_command}'. Rebuild the pinned Horizon package with Ocarina enabled.")
        endif()
    endforeach()

    include(corona_gpu_runtime)
    corona_configure_gpu_runtime()
    include(corona_hotfix)
    corona_configure_hotfix_runtime()
endmacro()
