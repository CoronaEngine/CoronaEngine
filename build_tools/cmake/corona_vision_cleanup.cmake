include_guard(GLOBAL)

# An incremental build can leave old files in both the plugin search path and
# the host directory. Remove only retired filenames before deploying plugins.
function(corona_remove_retired_vision_files deploy_target host_target)
    set(_files)
    foreach(_library IN ITEMS vision-UI vision-window)
        set(_name "${CMAKE_SHARED_LIBRARY_PREFIX}${_library}${CMAKE_SHARED_LIBRARY_SUFFIX}")
        list(APPEND _files "$<TARGET_FILE_DIR:vision-base>/${_name}"
                           "$<TARGET_FILE_DIR:${host_target}>/${_name}")
    endforeach()
    foreach(_module IN ITEMS
            vision-sensor-pinhole vision-sensor-realistic
            vision-filter-box vision-filter-triangle vision-filter-gaussian
            vision-filter-sinc vision-filter-mitchell vision-tonemapper-impl
            vision-warper-alias vision-warper-alias2d)
        set(_name "${CMAKE_SHARED_MODULE_PREFIX}${_module}${CMAKE_SHARED_MODULE_SUFFIX}")
        list(APPEND _files "$<TARGET_FILE_DIR:vision-sensor-thin_lens>/${_name}"
                           "$<TARGET_FILE_DIR:${host_target}>/${_name}")
    endforeach()
    add_custom_command(TARGET ${deploy_target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E rm -f ${_files}
        VERBATIM)
endfunction()
