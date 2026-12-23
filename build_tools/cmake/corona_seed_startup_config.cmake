if(NOT DEFINED STARTUP_CONFIG_SOURCE OR NOT DEFINED STARTUP_CONFIG_DESTINATION)
    message(FATAL_ERROR "Startup configuration source and destination are required")
endif()

set(_seed_script "${CMAKE_CURRENT_LIST_DIR}/../scripts/seed_startup_config.py")

if(DEFINED PYTHON_EXECUTABLE AND NOT "${PYTHON_EXECUTABLE}" STREQUAL "" AND EXISTS "${_seed_script}")
    set(_seed_args
        --source "${STARTUP_CONFIG_SOURCE}"
        --destination "${STARTUP_CONFIG_DESTINATION}"
    )
    if(DEFINED PLUGIN_ARGS)
        foreach(_plugin_arg IN LISTS PLUGIN_ARGS)
            list(APPEND _seed_args --plugin "${_plugin_arg}")
        endforeach()
    endif()
    execute_process(
        COMMAND "${PYTHON_EXECUTABLE}" "${_seed_script}" ${_seed_args}
        RESULT_VARIABLE _seed_result
    )
    if(NOT _seed_result EQUAL 0)
        message(FATAL_ERROR
            "[Corona:Startup] Failed to seed startup configuration (exit ${_seed_result})")
    endif()
else()
    # Files written by an older configuration stay intact; a user's plugin list
    # is never rewritten by a rebuild.
    if(NOT EXISTS "${STARTUP_CONFIG_DESTINATION}")
        configure_file("${STARTUP_CONFIG_SOURCE}" "${STARTUP_CONFIG_DESTINATION}" COPYONLY)
    endif()
endif()
