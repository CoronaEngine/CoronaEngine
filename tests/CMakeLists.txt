# Engine tests mirror the main source modules; cross-system tests live in integration.
# Ocarina discovers its backend, Slang builtins and plugins beside the executable.
function(corona_use_vision_test_runtime)
    foreach(_target IN LISTS ARGN)
        if(TARGET ${_target})
            set_target_properties(${_target} PROPERTIES
                RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:ocarina-backend-vulkan-compute>")
            add_dependencies(${_target} ocarina-backend-vulkan-compute copy_slang_headers)
        endif()
    endforeach()
endfunction()

add_subdirectory(kernel)
add_subdirectory(engine)
add_subdirectory(resource)
add_subdirectory(systems/display)
add_subdirectory(systems/geometry)
add_subdirectory(systems/mechanics)
add_subdirectory(systems/network)
add_subdirectory(systems/optics)
add_subdirectory(systems/script)
if(CORONA_ENABLE_CEF)
    # The UI tests exercise CEF transport and app lifecycle, so they only exist
    # where the CEF integration is built.
    add_subdirectory(systems/ui)
endif()
add_subdirectory(integration)
