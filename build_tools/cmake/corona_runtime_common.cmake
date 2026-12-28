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
        "${build_output}/*.dylib"
        "${build_output}/*.so"
        "${build_output}/*.so.*"
        "${build_output}/*.pak"
        "${build_output}/*.dat"
        "${build_output}/*.bin")
    set(_relative_files)
    foreach(_file IN LISTS _files)
        file(RELATIVE_PATH _relative "${build_output}" "${_file}")
        if(NOT CORONA_DIRECTL_RUNTIME_FILES AND _relative MATCHES "^vision-(integrator|framebuffer)-directl[.]dll$")
            continue()
        endif()
        list(APPEND _relative_files "${_relative}")
    endforeach()
    foreach(_file IN LISTS CORONA_DIRECTL_RUNTIME_FILES)
        if(NOT EXISTS "${build_output}/directl/${_file}")
            message(FATAL_ERROR "Missing DirectL runtime file: directl/${_file}. Rebuild corona_engine.")
        endif()
        list(APPEND _relative_files "directl/${_file}")
    endforeach()
    list(REMOVE_DUPLICATES _relative_files)
    set(${out_var} "${_relative_files}" PARENT_SCOPE)
endfunction()

# Assemble the installed macOS application bundle. The executable itself is
# installed by CMake into Contents/MacOS so it receives @loader_path RPATHs;
# this function brings in CEF, writes Info.plist and links the shared runtime
# directories/modules relative to the bundle (no absolute build-tree paths).
function(corona_runtime_prepare_macos_app dest build_output)
    set(_bundle "${dest}/corona_engine.app")
    set(_macos "${_bundle}/Contents/MacOS")
    if(NOT EXISTS "${_macos}/corona_engine")
        message(FATAL_ERROR
            "[Corona:Package] installed macOS host not found at ${_macos}/corona_engine")
    endif()
    set(_framework "${build_output}/corona_engine.app/Contents/Frameworks/Chromium Embedded Framework.framework")
    if(NOT IS_DIRECTORY "${_framework}")
        message(FATAL_ERROR "[Corona:Package] CEF framework not found at ${_framework}")
    endif()
    file(REMOVE_RECURSE "${_bundle}/Contents/Frameworks")
    file(MAKE_DIRECTORY "${_bundle}/Contents/Frameworks")
    file(COPY "${_framework}" DESTINATION "${_bundle}/Contents/Frameworks")
    file(WRITE "${_bundle}/Contents/Info.plist"
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>
<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">
<plist version=\"1.0\">
<dict>
    <key>CFBundleDevelopmentRegion</key><string>en</string>
    <key>CFBundleExecutable</key><string>corona_engine</string>
    <key>CFBundleIdentifier</key><string>com.corona.engine</string>
    <key>CFBundleName</key><string>corona_engine</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleSignature</key><string>????</string>
    <key>CFBundleVersion</key><string>1.0</string>
    <key>LSMinimumSystemVersion</key><string>12.0</string>
    <key>NSHighResolutionCapable</key><true/>
</dict>
</plist>
")
    set(_bundle_links plugins assets CabbageEditor CoronaEngine.json slang)
    file(GLOB _bundle_modules "${dest}/*.so")
    foreach(_module IN LISTS _bundle_modules)
        get_filename_component(_module_name "${_module}" NAME)
        list(APPEND _bundle_links "${_module_name}")
    endforeach()
    foreach(_item IN LISTS _bundle_links)
        if(EXISTS "${dest}/${_item}")
            set(_link "${_macos}/${_item}")
            file(REMOVE "${_link}")
            execute_process(
                COMMAND "${CMAKE_COMMAND}" -E create_symlink "../../../${_item}" "${_link}"
                RESULT_VARIABLE _link_result)
            if(NOT _link_result EQUAL 0)
                message(FATAL_ERROR
                    "[Corona:Package] failed to create relative bundle link ${_item}")
            endif()
        endif()
    endforeach()
endfunction()

function(corona_runtime_collect_macos_app out_var dest)
    set(_app_files)
    if(IS_DIRECTORY "${dest}/corona_engine.app")
        file(GLOB_RECURSE _app_candidates LIST_DIRECTORIES false
            RELATIVE "${dest}"
            "${dest}/corona_engine.app/*")
        foreach(_relative IN LISTS _app_candidates)
            if(NOT IS_SYMLINK "${dest}/${_relative}")
                list(APPEND _app_files "${_relative}")
            endif()
        endforeach()
    endif()
    set(${out_var} "${_app_files}" PARENT_SCOPE)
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
