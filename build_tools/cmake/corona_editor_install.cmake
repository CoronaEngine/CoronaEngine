# ==============================================================================
# corona_editor_install.cmake
#
# Install-time script (invoked from an install(CODE) block registered by
# corona_install_editor_package()). It mirrors the selection rules of the old
# build_tools/package_editor.py:
#   * whitelist the deployed runtime files from the build tree;
#   * skip debug symbols, import libraries, logs and user caches;
#   * prune CEF locales to the shipping set unless KEEP_ALL_LOCALES is on;
#   * add VERSION.txt, README, launcher, manifest.json and, when available,
#     corona_python_bridge.dll.
#
# Inputs (set by the install(CODE) block):
#   CORONA_EDITOR_BUILD_OUTPUT, CORONA_EDITOR_CONFIG, CORONA_EDITOR_VERSION,
#   CORONA_EDITOR_REVISION, CORONA_EDITOR_SOURCE_DIR, CORONA_EDITOR_BINARY_DIR,
#   CORONA_EDITOR_PACKAGE_KEEP_ALL_LOCALES, CORONA_EDITOR_PACKAGE_PYTHON_BRIDGE,
#   CORONA_EDITOR_TEMPLATE_DIR, CMAKE_INSTALL_PREFIX.
# ==============================================================================

set(_corona_output "${CORONA_EDITOR_BUILD_OUTPUT}")
set(_corona_dest "${CMAKE_INSTALL_PREFIX}")
include("${CORONA_BUILD_TOOLS_DIR}/cmake/corona_runtime_common.cmake")

if(NOT DEFINED CORONA_ENABLE_PYTHON)
    set(CORONA_ENABLE_PYTHON ON)
endif()

if(NOT IS_DIRECTORY "${_corona_output}")
    message(FATAL_ERROR
        "[Corona:Package] Build output directory not found: ${_corona_output}\n"
        "Build the corona_engine target first, then run the package target.")
endif()
if(NOT EXISTS "${_corona_output}/corona_engine.exe")
    message(FATAL_ERROR
        "[Corona:Package] corona_engine.exe not found in ${_corona_output}; "
        "build the corona_engine target first.")
endif()

# ------------------------------------------------------------------------------
# Collect the whitelist from the deployed build output directory.
# ------------------------------------------------------------------------------
set(_corona_keep_locales "zh-CN.pak" "zh-TW.pak" "en-US.pak" "en-GB.pak")

set(_corona_candidates)

# Root-level files: the host itself, the startup seed, and all runtime binaries
# (DLLs, CEF resources, ICU data, snapshot blobs).
corona_runtime_collect_root(_corona_root_files "${_corona_output}")
list(APPEND _corona_candidates ${_corona_root_files})

# Whole directories: editor payload, plugin modules (including the Python
# plugin's own runtime), shared assets, Slang modules and CEF locales.
set(_corona_runtime_dirs CabbageEditor assets slang locales)
if(CORONA_ENABLE_PYTHON)
    list(APPEND _corona_runtime_dirs plugins)
endif()
foreach(_directory IN LISTS _corona_runtime_dirs)
    if(IS_DIRECTORY "${_corona_output}/${_directory}")
        file(GLOB_RECURSE _corona_dir_files LIST_DIRECTORIES false
            RELATIVE "${_corona_output}"
            "${_corona_output}/${_directory}/*")
        list(APPEND _corona_candidates ${_corona_dir_files})
    endif()
endforeach()

list(REMOVE_DUPLICATES _corona_candidates)

set(_corona_payload)
foreach(_relative IN LISTS _corona_candidates)
    corona_runtime_relative_excluded(_skip "${_relative}")
    get_filename_component(_name "${_relative}" NAME)

    if(NOT CORONA_EDITOR_PACKAGE_KEEP_ALL_LOCALES AND _relative MATCHES "^locales/")
        if(NOT _name IN_LIST _corona_keep_locales)
            set(_skip TRUE)
        endif()
    endif()

    # Python owns its own runtime under plugins/python/. An incremental build
    # from the old layout can leave Python DLLs at the host root; never ship those.
    if(_relative MATCHES "^python[^/]*\\.[dD][lL][lL]$")
        set(_skip TRUE)
    endif()

    # Frontend/node_modules is a build-time dependency only. The runtime loads
    # Frontend/dist/index.html; pnpm's junction farm (259 reparse points) must
    # not be duplicated into the distribution and cannot be installed without
    # symlink privileges on Windows.
    if(_relative MATCHES "^CabbageEditor/Frontend/node_modules(/|$)")
        set(_skip TRUE)
    endif()

    if(NOT _skip)
        list(APPEND _corona_payload "${_relative}")
    endif()
endforeach()

# A newer DLL in a sibling build can have a different engine or Horizon ABI.
# The shared SDK owns its C API directly and does not build a separate bridge.
list(REMOVE_ITEM _corona_payload "corona_python_bridge.dll")
set(_corona_bridge_source "")
if(CORONA_EDITOR_PACKAGE_PYTHON_BRIDGE)
    if(CORONA_EDITOR_PYTHON_BRIDGE_FILE)
        get_filename_component(_bridge_name "${CORONA_EDITOR_PYTHON_BRIDGE_FILE}" NAME)
        if(NOT EXISTS "${CORONA_EDITOR_PYTHON_BRIDGE_FILE}"
                OR IS_DIRECTORY "${CORONA_EDITOR_PYTHON_BRIDGE_FILE}"
                OR NOT _bridge_name STREQUAL "corona_python_bridge.dll")
            message(FATAL_ERROR "[Corona:Package] Invalid CORONA_EDITOR_PYTHON_BRIDGE_FILE: ${CORONA_EDITOR_PYTHON_BRIDGE_FILE}")
        endif()
        set(_corona_bridge_source "${CORONA_EDITOR_PYTHON_BRIDGE_FILE}")
    elseif(NOT CORONA_EDITOR_SDK_SHARED)
        set(_candidate "${CORONA_EDITOR_BINARY_DIR}/tests/examples/python_bridge/${CORONA_EDITOR_CONFIG}/corona_python_bridge.dll")
        if(EXISTS "${_candidate}" AND NOT IS_DIRECTORY "${_candidate}")
            set(_corona_bridge_source "${_candidate}")
        endif()
    endif()
    if(_corona_bridge_source)
        list(APPEND _corona_payload "corona_python_bridge.dll")
        message(STATUS "[Corona:Package] Python bridge: ${_corona_bridge_source}")
    else()
        message(STATUS
            "[Corona:Package] corona_python_bridge.dll not found for config "
            "${CORONA_EDITOR_CONFIG}; the package will not include the Python C bridge")
    endif()
endif()

list(REMOVE_DUPLICATES _corona_payload)
list(SORT _corona_payload COMPARE STRING CASE INSENSITIVE)

if(NOT _corona_payload)
    message(FATAL_ERROR
        "[Corona:Package] No runtime files matched the editor package whitelist "
        "in ${_corona_output}")
endif()

# ------------------------------------------------------------------------------
# Copy the payload, grouped by destination directory.
# ------------------------------------------------------------------------------
set(_corona_dest_dirs)
foreach(_relative IN LISTS _corona_payload)
    get_filename_component(_relative_dir "${_relative}" DIRECTORY)
    # CMake drops an empty first list item. Keep root-level executables and
    # DLLs in a named group even when they sort before all subdirectories.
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
        if(_relative STREQUAL "corona_python_bridge.dll" AND _corona_bridge_source)
            list(APPEND _absolute_files "${_corona_bridge_source}")
        else()
            list(APPEND _absolute_files "${_corona_output}/${_relative}")
        endif()
    endforeach()
    if(_relative_dir)
        set(_target_dir "${_corona_dest}/${_relative_dir}")
    else()
        set(_target_dir "${_corona_dest}")
    endif()
    file(INSTALL DESTINATION "${_target_dir}" TYPE FILE FILES ${_absolute_files})
endforeach()

# ------------------------------------------------------------------------------
# Manifest, version and user-facing documents.
# ------------------------------------------------------------------------------
string(TIMESTAMP _corona_now "%Y-%m-%dT%H:%M:%S%z")
if(NOT _corona_now MATCHES "[+-][0-9][0-9]:?[0-9][0-9]$")
    string(TIMESTAMP _corona_now "%Y-%m-%dT%H:%M:%S")
endif()

set(_corona_json_files "")
set(_corona_count 0)
set(_corona_payload_bytes 0)
foreach(_relative IN LISTS _corona_payload)
    if(_relative STREQUAL "corona_python_bridge.dll" AND _corona_bridge_source)
        set(_source "${_corona_bridge_source}")
    else()
        set(_source "${_corona_output}/${_relative}")
    endif()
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
math(EXPR _corona_file_count "${_corona_count} + 3")

file(WRITE "${_corona_dest}/VERSION.txt"
    "product: Corona Engine Editor\n"
    "version: ${CORONA_EDITOR_VERSION}\n"
    "revision: ${CORONA_EDITOR_REVISION}\n"
    "platform: windows-x64\n"
    "config: ${CORONA_EDITOR_CONFIG}\n"
    "built: ${_corona_now}\n")

file(READ "${CORONA_EDITOR_TEMPLATE_DIR}/README-运行说明.txt" _corona_readme)
file(WRITE "${_corona_dest}/README-运行说明.txt" "${_corona_readme}")

file(READ "${CORONA_EDITOR_TEMPLATE_DIR}/launch.cmd" _corona_launch)
string(REPLACE "\r\n" "\n" _corona_launch "${_corona_launch}")
string(REPLACE "\n" "\r\n" _corona_launch "${_corona_launch}")
string(ASCII 239 187 191 _corona_bom)
file(WRITE "${_corona_dest}/启动 Corona Engine.cmd" "${_corona_bom}${_corona_launch}")

string(CONCAT _corona_manifest
    "{\n"
    "  \"product\": \"Corona Engine Editor\",\n"
    "  \"version\": \"${CORONA_EDITOR_VERSION}\",\n"
    "  \"revision\": \"${CORONA_EDITOR_REVISION}\",\n"
    "  \"platform\": \"windows-x64\",\n"
    "  \"configuration\": \"${CORONA_EDITOR_CONFIG}\",\n"
    "  \"generated_at\": \"${_corona_now}\",\n"
    "  \"file_count\": ${_corona_file_count},\n"
    "  \"payload_bytes\": ${_corona_payload_bytes},\n"
    "  \"files\": [\n"
    "${_corona_json_files}\n"
    "  ]\n"
    "}\n")
file(WRITE "${_corona_dest}/manifest.json" "${_corona_manifest}")

message(STATUS
    "[Corona:Package] Installed ${_corona_count} editor files "
    "(${_corona_payload_bytes} bytes) to ${_corona_dest}")
