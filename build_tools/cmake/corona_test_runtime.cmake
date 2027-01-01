# Make CTest (including CLion's All CTest configuration) independent of the
# launching shell's toolchain activation on Windows.
include_guard(GLOBAL)

function(_corona_apply_test_runtime directory)
    get_property(_tests DIRECTORY "${directory}" PROPERTY TESTS)
    if(_tests)
        # Append so individual tests keep their own environment settings.
        set_property(TEST ${_tests} DIRECTORY "${directory}" APPEND PROPERTY
            ENVIRONMENT_MODIFICATION ${ARGN})
    endif()

    get_property(_subdirectories DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
    foreach(_subdirectory IN LISTS _subdirectories)
        _corona_apply_test_runtime("${_subdirectory}" ${ARGN})
    endforeach()
endfunction()

function(corona_configure_test_runtime directory)
    if(NOT WIN32)
        return()
    endif()

    set(_runtime_files)
    foreach(_plugin IN LISTS CORONA_PLUGIN_NAMES)
        get_target_property(_plugin_files "${CORONA_PLUGIN_TARGET_${_plugin}}" INTERFACE_CORONA_RUNTIME_DEPS)
        if(_plugin_files)
            list(APPEND _runtime_files ${_plugin_files})
        endif()
    endforeach()

    set(_runtime_directories)
    foreach(_runtime_file IN LISTS _runtime_files)
        get_filename_component(_runtime_directory "${_runtime_file}" DIRECTORY)
        list(APPEND _runtime_directories "${_runtime_directory}")
    endforeach()
    # These libraries share the renderer runtime directory. Resolve it per
    # configuration rather than assuming a single-config bin directory.
    foreach(_runtime_target IN ITEMS vision-base corona-gpu-runtime Horizon::ocarina-core)
        if(TARGET ${_runtime_target})
            list(APPEND _runtime_directories "$<TARGET_FILE_DIR:${_runtime_target}>")
        endif()
    endforeach()
    if(DEFINED Horizon_PACKAGE_RUNTIME_DIR AND EXISTS "${Horizon_PACKAGE_RUNTIME_DIR}")
        list(APPEND _runtime_directories "${Horizon_PACKAGE_RUNTIME_DIR}")
    endif()
    list(REMOVE_DUPLICATES _runtime_directories)

    set(_environment)
    foreach(_runtime_directory IN LISTS _runtime_directories)
        list(APPEND _environment "PATH=path_list_prepend:${_runtime_directory}")
    endforeach()
    if(_environment)
        _corona_apply_test_runtime("${directory}" ${_environment})
    endif()
endfunction()
