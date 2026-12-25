include_guard(GLOBAL)

# MSVC's export-all pass scans object files but does not inspect static
# libraries on the link line. Feed every installed member to the DLL intact.
function(_corona_export_gpu_archive target archive)
    get_target_property(_library ${archive} LOCATION)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_library}")
    execute_process(
        COMMAND "${CMAKE_AR}" /NOLOGO /LIST "${_library}"
        OUTPUT_VARIABLE _members OUTPUT_STRIP_TRAILING_WHITESPACE
        COMMAND_ERROR_IS_FATAL ANY)
    string(REPLACE "\n" ";" _members "${_members}")
    get_filename_component(_name "${_library}" NAME_WE)
    set(_directory "${CMAKE_CURRENT_BINARY_DIR}/gpu-objects/${_name}")
    file(MAKE_DIRECTORY "${_directory}")
    set(_index 0)
    foreach(_member IN LISTS _members)
        math(EXPR _index "${_index} + 1")
        set(_object "${_directory}/${_index}.obj")
        add_custom_command(OUTPUT "${_object}"
            COMMAND "${CMAKE_AR}" /NOLOGO "/EXTRACT:${_member}" "/OUT:${_object}" "${_library}"
            WORKING_DIRECTORY "${_directory}" DEPENDS "${_library}" VERBATIM)
        set_source_files_properties("${_object}" PROPERTIES EXTERNAL_OBJECT TRUE)
        target_sources(${target} PRIVATE "${_object}")
    endforeach()
endfunction()

function(corona_configure_gpu_runtime)
    if(TARGET corona-gpu-runtime)
        return()
    endif()
    get_filename_component(_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../.." ABSOLUTE)
    file(GLOB _sources CONFIGURE_DEPENDS "${_root}/src/vision/gpu_runtime/*.cpp")
    add_library(corona-gpu-runtime SHARED ${_sources} "${_root}/src/core/gpu_audit.cpp")
    set_target_properties(corona-gpu-runtime PROPERTIES
        LINKER_LANGUAGE CXX WINDOWS_EXPORT_ALL_SYMBOLS ON
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    target_compile_features(corona-gpu-runtime PUBLIC cxx_std_20)
    target_compile_definitions(corona-gpu-runtime PRIVATE CORONA_GPU_RUNTIME_BUILD=1)
    target_include_directories(corona-gpu-runtime PUBLIC "${_root}/src/vision" "${_root}/src")
    if(MSVC)
        target_compile_options(corona-gpu-runtime PRIVATE /bigobj)
        # The exported archive members generate a large import table. Link in
        # one pass, avoiding an incremental relink to embed the DLL manifest.
        target_link_options(corona-gpu-runtime PRIVATE /INCREMENTAL:NO)
    endif()

    # HardwareContext and the EDSL caches use module-local statics. Keep the
    # three implementation archives private to one process-wide shared owner.
    target_link_libraries(corona-gpu-runtime
        PUBLIC Horizon::ocarina-include Horizon::ocarina-ast Horizon::ocarina-math
               Horizon::logging
        PRIVATE Horizon::ocarina-native)
    if(UNIX AND NOT APPLE)
        # Horizon's display wrapper calls XOpenDisplay directly. Keep the
        # system dependency on the GPU runtime so shared SDK/engine consumers
        # do not inherit undefined X11 symbols at link time.
        find_package(X11 REQUIRED)
        target_link_libraries(corona-gpu-runtime PUBLIC X11::X11)
    endif()
    foreach(_archive IN ITEMS Horizon::Horizon Horizon::ocarina-dsl Horizon::ocarina-generator)
        if(MSVC)
            _corona_export_gpu_archive(corona-gpu-runtime ${_archive})
        else()
            set_property(TARGET corona-gpu-runtime PROPERTY
                "LINK_LIBRARY_OVERRIDE_${_archive}" WHOLE_ARCHIVE)
        endif()
    endforeach()
    # Stage the renderer dependencies once for all modules and GPU tests that
    # share this output directory, even when the host app is disabled.
    horizon_copy_runtime_dependencies(corona-gpu-runtime)
endfunction()
