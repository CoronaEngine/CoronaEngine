# ==============================================================================
# corona_runtime_common.cmake
#
# File-selection primitives shared by the editor and Player Runtime install
# scripts. The build tree is the source of deployed binaries; install scripts
# only choose which deployed files belong to each product.
# ==============================================================================

include_guard(GLOBAL)

function(corona_runtime_collect_root out_var build_output)
    file(GLOB _files LIST_DIRECTORIES false
        "${build_output}/corona_engine.exe"
        "${build_output}/corona_engine"
        "${build_output}/CoronaEngine.json"
        "${build_output}/chrome-sandbox"
        "${build_output}/vk_swiftshader_icd.json"
        "${build_output}/*.dll"
        "${build_output}/*.so"
        "${build_output}/*.so.*"
        "${build_output}/*.pak"
        "${build_output}/*.dat"
        "${build_output}/*.bin")
    set(_relative_files)
    foreach(_file IN LISTS _files)
        file(RELATIVE_PATH _relative "${build_output}" "${_file}")
        list(APPEND _relative_files "${_relative}")
    endforeach()
    list(REMOVE_DUPLICATES _relative_files)
    set(${out_var} "${_relative_files}" PARENT_SCOPE)
endfunction()

function(corona_runtime_relative_excluded out_var relative)
    set(_skip FALSE)
    get_filename_component(_name "${relative}" NAME)
    get_filename_component(_extension "${relative}" EXT)
    string(TOLOWER "${_extension}" _extension)

    if(_name STREQUAL "CoronaEditor.ini")
        set(_skip TRUE)
    endif()
    if(_extension IN_LIST _corona_excluded_suffixes)
        set(_skip TRUE)
    endif()
    get_filename_component(_relative_dir "${relative}" DIRECTORY)
    if(_relative_dir)
        string(REPLACE "/" ";" _dir_parts "${_relative_dir}")
        foreach(_part IN LISTS _dir_parts)
            if(_part IN_LIST _corona_excluded_dir_parts)
                set(_skip TRUE)
            endif()
        endforeach()
    endif()
    set(${out_var} "${_skip}" PARENT_SCOPE)
endfunction()

set(_corona_excluded_dir_parts ".cache" "logs" "cef_root" "cache" "models" "media")
set(_corona_excluded_suffixes ".pdb" ".ilk" ".exp" ".lib" ".log" ".ipdb")
