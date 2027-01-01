
# This host's write policy refuses directory creation under %TEMP% for the test binaries, which
# breaks any fixture that lives there. Point TMP/TEMP at a writable directory inside the build
# tree for every test registered in the calling directory.
set(CORONA_TEST_TEMP_DIR "${CMAKE_BINARY_DIR}/test-temp")
file(MAKE_DIRECTORY "${CORONA_TEST_TEMP_DIR}")
function(corona_tests_use_local_temp)
    get_property(_corona_directory_tests DIRECTORY PROPERTY TESTS)
    if(_corona_directory_tests)
        set_tests_properties(${_corona_directory_tests} PROPERTIES
            ENVIRONMENT_MODIFICATION
            "TMP=set:${CORONA_TEST_TEMP_DIR};TEMP=set:${CORONA_TEST_TEMP_DIR}")
    endif()
endfunction()

# Engine tests mirror the main source modules; cross-system tests live in integration.
# Put GPU tests next to the Vision modules and stage Slang beside the executables.
# ShaderFiles uses the executable directory even when CTest overrides the cwd.
function(corona_use_vision_test_runtime)
    foreach(_target IN LISTS ARGN)
        if(TARGET ${_target})
            set_target_properties(${_target} PROPERTIES
                RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:corona-gpu-runtime>")
            add_dependencies(${_target} corona-gpu-runtime)
        endif()
    endforeach()
endfunction()

if(TARGET corona_html_service)
    add_subdirectory(systems/ui/adapter)
endif()
add_subdirectory(plugin)
add_subdirectory(plugin_host)
add_subdirectory(kernel)
add_subdirectory(engine)
add_subdirectory(resource)
if(VISION_BUILD_TESTS)
    add_subdirectory(vision)
endif()
add_subdirectory(systems/display)
add_subdirectory(systems/geometry)
add_subdirectory(systems/mechanics)
add_subdirectory(systems/network)
add_subdirectory(systems/optics)
if(CORONA_ENABLE_PYTHON)
    add_subdirectory(systems/script)
endif()
# Protocol and mailbox tests also run without either optional host.
add_subdirectory(systems/ui)
add_subdirectory(sdk)
add_subdirectory(services)
add_subdirectory(sdk/reflection)
add_subdirectory(integration)
# Consumer programs that used to live under examples/ (bridge_smoke,
# python_bridge, sdk_scene, shared_sdk_smoke).
add_subdirectory(examples)
