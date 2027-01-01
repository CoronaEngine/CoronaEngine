# ==============================================================================
# corona_runtime_common.cmake
#
# File-selection primitives shared by the editor and Player Runtime install
# scripts. The build tree is the source of deployed binaries; install scripts
# only choose which deployed files belong to each product.
# ==============================================================================

include_guard(GLOBAL)

function(corona_runtime_collect_root out_var build_output)
    set(_patterns)
    foreach(_file IN LISTS CORONA_PACKAGE_ROOT_FILES)
        list(APPEND _patterns "${build_output}/${_file}")
    endforeach()
    file(GLOB _files LIST_DIRECTORIES false
        "${build_output}/corona_engine.exe"
        "${build_output}/corona_engine"
        "${build_output}/CoronaEngine.json"
        ${_patterns}
        "${build_output}/*.dll"
        "${build_output}/*.dylib"
        "${build_output}/*.so"
        "${build_output}/*.so.*"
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

# Assemble the installed macOS application bundle. The executable itself is
# installed by CMake into Contents/MacOS so it receives @loader_path RPATHs;
# this function copies plugin frameworks, writes Info.plist and links the shared runtime
# directories/modules relative to the bundle (no absolute build-tree paths).
function(corona_runtime_prepare_macos_app dest build_output)
    set(_bundle "${dest}/corona_engine.app")
    set(_macos "${_bundle}/Contents/MacOS")
    if(NOT EXISTS "${_macos}/corona_engine")
        message(FATAL_ERROR
            "[Corona:Package] installed macOS host not found at ${_macos}/corona_engine")
    endif()
    foreach(_name IN LISTS CORONA_PACKAGE_FRAMEWORKS)
        set(_framework "${build_output}/corona_engine.app/Contents/Frameworks/${_name}")
        if(NOT IS_DIRECTORY "${_framework}")
            message(FATAL_ERROR "[Corona:Package] Missing framework: ${_framework}")
        endif()
        file(COPY "${_framework}" DESTINATION "${_bundle}/Contents/Frameworks")
    endforeach()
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

    if(relative IN_LIST CORONA_PACKAGE_SKIP_FILES)
        set(_skip TRUE)
    endif()
    foreach(pattern IN LISTS CORONA_PACKAGE_EXCLUDE)
        if(relative MATCHES "${pattern}")
            set(_skip TRUE)
        endif()
    endforeach()
    if(_name STREQUAL "CoronaEditor.ini")
        set(_skip TRUE)
    endif()
    if(_extension IN_LIST _corona_excluded_suffixes)
        set(_skip TRUE)
    endif()
    get_filename_component(_relative_dir "${relative}" DIRECTORY)
    if(relative MATCHES "^plugins/[^/]+/")
        # The plugin name and its assets (e.g. models/ or media/) are not host caches.
        string(REGEX REPLACE "^plugins/[^/]+/?" "" _relative_dir "${_relative_dir}")
        set(_corona_excluded_dir_parts ".cache" "logs" "cache")
    endif()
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

set(_corona_excluded_dir_parts ".cache" "logs" "cache" "models" "media")
set(_corona_excluded_suffixes ".pdb" ".ilk" ".exp" ".lib" ".log" ".ipdb")

# Plugin scripts run only from configured source directories. The staging
# tree and installed package supply data only, never executable CMake code.
function(corona_package_file relative source)
    get_filename_component(_file "${source}" NAME)
    get_filename_component(_dest "${relative}" NAME)
    if(NOT EXISTS "${source}" OR IS_DIRECTORY "${source}" OR NOT _file STREQUAL _dest
       OR IS_ABSOLUTE "${relative}" OR relative MATCHES "(^|/)[.][.](/|$)")
        message(FATAL_ERROR "[Corona:Package] Invalid file mapping: ${source} -> ${relative}")
    endif()
    string(MD5 _key "${relative}")
    if(DEFINED _corona_source_${_key} AND NOT "${_corona_source_${_key}}" STREQUAL "${source}")
        message(FATAL_ERROR "[Corona:Package] Conflicting sources for ${relative}")
    endif()
    set(_corona_source_${_key} "${source}" PARENT_SCOPE)
    list(APPEND _corona_payload "${relative}")
    set(_corona_payload "${_corona_payload}" PARENT_SCOPE)
endfunction()

# Included at install time. Keep the source map in the caller for copying
# files and for computing the hashes of the same payload.
macro(corona_runtime_collect_plugins product)
    if(NOT DEFINED CORONA_PLUGIN_ROOT)
        set(CORONA_PLUGIN_ROOT "${CORONA_BUILD_TOOLS_DIR}/../plugins")
    endif()
    set(CORONA_PACKAGE_PRODUCT "${product}")
    set(CORONA_PACKAGE_DIRS assets slang)
    set(CORONA_PACKAGE_FRAMEWORKS)
    set(CORONA_PACKAGE_EXECUTABLES)
    set(CORONA_PACKAGE_ROOT_FILES)
    set(CORONA_PACKAGE_SKIP_FILES)
    set(CORONA_PACKAGE_EXCLUDE)
    if(WIN32)
        # Pre-plugin Windows builds left loose libraries in the output root.
        # Keep these exclusions even when the original plugin is absent.
        file(STRINGS "${CORONA_BUILD_TOOLS_DIR}/packaging/obsolete-root-files.txt" CORONA_PACKAGE_EXCLUDE)
    endif()
    if(CORONA_PACKAGE_PRODUCT STREQUAL "editor")
        # The built frontend is self-contained. Never traverse the source or
        # package manager tree, including junctions left by older builds.
        list(APPEND CORONA_PACKAGE_DIRS CabbageEditor/Frontend/dist)
    endif()
    if(_corona_platform MATCHES "^macos-")
        list(APPEND CORONA_PACKAGE_SKIP_FILES corona_engine)
    endif()

    set(_corona_payload)
    set(_corona_plugins_json "[]")
    foreach(_plugin IN LISTS CORONA_PLUGIN_NAMES)
        list(APPEND CORONA_PACKAGE_DIRS "plugins/${_plugin}")
        set(_plugin_dir "${CORONA_PLUGIN_ROOT}/${_plugin}")
        if(DEFINED CORONA_PLUGIN_FILE_${_plugin})
            set(_module "plugins/${_plugin}/${CORONA_PLUGIN_FILE_${_plugin}}")
            if(NOT EXISTS "${_corona_output}/${_module}")
                message(FATAL_ERROR "[Corona:Package] Missing plugin module: ${_module}")
            endif()
            file(READ "${_plugin_dir}/plugin.json" _manifest)
            string(JSON _item SET "{}" name "\"${_plugin}\"")
            string(JSON _item SET "${_item}" module "\"${_module}\"")
            string(JSON _player ERROR_VARIABLE _missing GET "${_manifest}" player)
            if(NOT _missing)
                string(JSON _item SET "${_item}" player "${_player}")
            endif()
            string(JSON _count LENGTH "${_corona_plugins_json}")
            string(JSON _corona_plugins_json SET "${_corona_plugins_json}" ${_count} "${_item}")
        endif()
        include("${_plugin_dir}/package.cmake" OPTIONAL)
    endforeach()

    corona_runtime_collect_root(_candidates "${_corona_output}")
    foreach(_directory IN LISTS CORONA_PACKAGE_DIRS)
        if(IS_DIRECTORY "${_corona_output}/${_directory}")
            file(GLOB_RECURSE _directory_files LIST_DIRECTORIES false
                RELATIVE "${_corona_output}" "${_corona_output}/${_directory}/*")
            list(APPEND _candidates ${_directory_files})
        endif()
    endforeach()
    foreach(_relative IN LISTS _candidates)
        corona_runtime_relative_excluded(_skip "${_relative}")
        if(NOT _skip)
            list(APPEND _corona_payload "${_relative}")
        endif()
    endforeach()
endmacro()

function(corona_runtime_set_permissions dest)
    foreach(_file IN LISTS CORONA_PACKAGE_EXECUTABLES)
        if(EXISTS "${dest}/${_file}")
            file(CHMOD "${dest}/${_file}"
                PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE
                            GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
        endif()
    endforeach()
endfunction()

function(corona_runtime_install_payload)
    set(_corona_dest_dirs)
    foreach(_relative IN LISTS _corona_payload)
        get_filename_component(_relative_dir "${_relative}" DIRECTORY)
        # CMake drops a leading empty list entry. Give the root a real key.
        if(_relative_dir STREQUAL "")
            set(_relative_dir ".")
        endif()
        string(MD5 _key "${_relative_dir}")
        if(NOT DEFINED _corona_files_${_key})
            set(_corona_files_${_key} "")
            list(APPEND _corona_dest_dirs "${_relative_dir}")
        endif()
        list(APPEND _corona_files_${_key} "${_relative}")
    endforeach()

    file(MAKE_DIRECTORY "${_corona_dest}")
    foreach(_relative_dir IN LISTS _corona_dest_dirs)
        string(MD5 _key "${_relative_dir}")
        set(_absolute_files)
        foreach(_relative IN LISTS _corona_files_${_key})
            if(_relative IN_LIST _corona_preinstalled)
                continue()
            endif()
            string(MD5 _source_key "${_relative}")
            if(DEFINED _corona_source_${_source_key})
                list(APPEND _absolute_files "${_corona_source_${_source_key}}")
            else()
                list(APPEND _absolute_files "${_corona_output}/${_relative}")
            endif()
        endforeach()
        if(_absolute_files)
            file(INSTALL DESTINATION "${_corona_dest}/${_relative_dir}" TYPE FILE FILES ${_absolute_files})
        endif()
    endforeach()
    corona_runtime_set_permissions("${_corona_dest}")
endfunction()

# Both products publish exactly the files copied by the same install rules.
macro(corona_runtime_finalize_payload)
    if(NOT _corona_payload)
        message(FATAL_ERROR "[Corona:Package] Empty ${CORONA_PACKAGE_PRODUCT} payload")
    endif()

    list(REMOVE_DUPLICATES _corona_payload)
    list(SORT _corona_payload COMPARE STRING CASE INSENSITIVE)

    # Native targets are already installed (with rewritten search paths) before
    # this script runs. Do not overwrite them with build-tree copies; report their
    # final installed bytes in the manifest instead.
    set(_corona_preinstalled)
    if(UNIX)
        # Include the CMake-installed native closure in the manifest even when those
        # libraries are not present in the build output directory.
        set(_corona_installed_patterns "${_corona_dest}/*.so*")
        if(APPLE)
            list(APPEND _corona_installed_patterns "${_corona_dest}/*.dylib")
        else()
            list(APPEND _corona_installed_patterns "${_corona_dest}/corona_engine")
        endif()
        file(GLOB _corona_installed_native LIST_DIRECTORIES false
            ${_corona_installed_patterns})
        foreach(_absolute IN LISTS _corona_installed_native)
            get_filename_component(_relative "${_absolute}" NAME)
            list(APPEND _corona_payload "${_relative}")
            list(APPEND _corona_preinstalled "${_relative}")
        endforeach()
        if(_corona_preinstalled)
            list(REMOVE_DUPLICATES _corona_payload)
            list(SORT _corona_payload COMPARE STRING CASE INSENSITIVE)
        endif()
    endif()

    corona_runtime_install_payload()

    if(_corona_platform MATCHES "^macos-")
        corona_runtime_prepare_macos_app("${_corona_dest}" "${_corona_output}")
        corona_runtime_collect_macos_app(_corona_app_payload "${_corona_dest}")
        foreach(_relative IN LISTS _corona_app_payload)
            list(APPEND _corona_payload "${_relative}")
            list(APPEND _corona_preinstalled "${_relative}")
        endforeach()
        list(REMOVE_DUPLICATES _corona_payload)
        list(SORT _corona_payload COMPARE STRING CASE INSENSITIVE)
    endif()

    string(TIMESTAMP _corona_now "%Y-%m-%dT%H:%M:%S%z")
    if(NOT _corona_now MATCHES "[+-][0-9][0-9]:?[0-9][0-9]$")
        string(TIMESTAMP _corona_now "%Y-%m-%dT%H:%M:%S")
    endif()

    set(_corona_json_files "")
    set(_corona_count 0)
    set(_corona_payload_bytes 0)
    foreach(_relative IN LISTS _corona_payload)
        # Always describe the actual installed file, including rewritten native libraries.
        set(_source "${_corona_dest}/${_relative}")
        file(SIZE "${_source}" _size)
        file(SHA256 "${_source}" _sha)
        math(EXPR _corona_payload_bytes "${_corona_payload_bytes} + ${_size}")
        string(REPLACE "\\" "/" _json_path "${_relative}")
        string(REPLACE "\"" "\\\"" _json_path "${_json_path}")
        if(_corona_count GREATER 0)
            string(APPEND _corona_json_files ",\n")
        endif()
        string(APPEND _corona_json_files
            "    {\n"
            "      \"path\": \"${_json_path}\",\n"
            "      \"bytes\": ${_size},\n"
            "      \"sha256\": \"${_sha}\"\n"
            "    }")
        math(EXPR _corona_count "${_corona_count} + 1")
    endforeach()
endmacro()
