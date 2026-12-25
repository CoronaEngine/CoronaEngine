# ==============================================================================
# corona_player_install.cmake
#
# Install-time script for the Player Runtime component. It selects the deployed
# binaries, Python runtime, bundled assets and the explicit player Python file
# list from packaging/player/python-files.txt, then writes web/ and a manifest.
# ==============================================================================

include("${CORONA_BUILD_TOOLS_DIR}/cmake/corona_runtime_common.cmake")

if(NOT DEFINED CORONA_ENABLE_PYTHON)
    set(CORONA_ENABLE_PYTHON ON)
endif()

set(_corona_output "${CORONA_PLAYER_BUILD_OUTPUT}")
set(_corona_dest "${CMAKE_INSTALL_PREFIX}")
set(_corona_template "${CORONA_PLAYER_TEMPLATE_DIR}")
set(_corona_platform "windows-x64")
if(DEFINED CORONA_PLAYER_PLATFORM AND NOT CORONA_PLAYER_PLATFORM STREQUAL "")
    set(_corona_platform "${CORONA_PLAYER_PLATFORM}")
endif()

if(NOT IS_DIRECTORY "${_corona_output}")
    message(FATAL_ERROR
        "[Corona:Player] Build output directory not found: ${_corona_output}\n"
        "Build the corona_engine target first, then run package-player.")
endif()
set(_corona_executable "corona_engine${CMAKE_EXECUTABLE_SUFFIX}")
if(DEFINED CORONA_PLAYER_EXECUTABLE AND NOT CORONA_PLAYER_EXECUTABLE STREQUAL "")
    set(_corona_executable "${CORONA_PLAYER_EXECUTABLE}")
endif()
if(NOT EXISTS "${_corona_output}/${_corona_executable}")
    message(FATAL_ERROR
        "[Corona:Player] ${_corona_executable} not found in ${_corona_output}; "
        "build the corona_engine target first.")
endif()

set(_corona_payload)

corona_runtime_collect_root(_corona_root_files "${_corona_output}")
foreach(_relative IN LISTS _corona_root_files)
    corona_runtime_relative_excluded(_skip "${_relative}")
    if(_relative MATCHES "^python[^/]*\\.[dD][lL][lL]$")
        set(_skip TRUE)
    endif()
    if(_corona_platform MATCHES "^macos-" AND _relative STREQUAL "corona_engine")
        # The host is launched from corona_engine.app/Contents/MacOS.
        set(_skip TRUE)
    endif()
    if(NOT _skip)
        list(APPEND _corona_payload "${_relative}")
    endif()
endforeach()

set(_corona_player_dirs assets slang locales)
if(CORONA_ENABLE_PYTHON)
    list(APPEND _corona_player_dirs plugins)
endif()
foreach(_directory IN LISTS _corona_player_dirs)
    if(IS_DIRECTORY "${_corona_output}/${_directory}")
        file(GLOB_RECURSE _directory_files LIST_DIRECTORIES false
            RELATIVE "${_corona_output}"
            "${_corona_output}/${_directory}/*")
        foreach(_relative IN LISTS _directory_files)
            corona_runtime_relative_excluded(_skip "${_relative}")
            if(NOT _skip)
                list(APPEND _corona_payload "${_relative}")
            endif()
        endforeach()
    endif()
endforeach()

# Player Python is an explicit allow-list. No editor services, MCP tooling,
# Frontend source or tests enter the package. The build output holds the
# embedded Python copy when editor resources were deployed; a player build with
# BUILD_CORONA_EDITOR=OFF packages the same allow-list from the source tree.
if(CORONA_ENABLE_PYTHON)
    set(_python_source "${CORONA_PLAYER_PYTHON_SOURCE_DIR}")
    if(NOT _python_source)
        set(_python_source "${_corona_output}/CabbageEditor")
    endif()
    set(_python_manifest "${_corona_template}/python-files.txt")
    if(NOT EXISTS "${_python_manifest}")
        message(FATAL_ERROR "[Corona:Player] Python payload list not found: ${_python_manifest}")
    endif()
    file(STRINGS "${_python_manifest}" _python_entries)
    foreach(_entry IN LISTS _python_entries)
        string(STRIP "${_entry}" _entry)
        if(_entry STREQUAL "" OR _entry MATCHES "^#")
            continue()
        endif()
        if(_entry MATCHES "/$")
            file(GLOB_RECURSE _python_files LIST_DIRECTORIES false
                RELATIVE "${_corona_output}/CabbageEditor"
                "${_corona_output}/CabbageEditor/${_entry}*.py")
            if(_python_files)
                foreach(_relative IN LISTS _python_files)
                    list(APPEND _corona_payload "CabbageEditor/${_relative}")
                endforeach()
            else()
                file(GLOB_RECURSE _python_files LIST_DIRECTORIES false
                    RELATIVE "${_python_source}"
                    "${_python_source}/${_entry}*.py")
                foreach(_relative IN LISTS _python_files)
                    set(_relative_path "CabbageEditor/${_relative}")
                    list(APPEND _corona_payload "${_relative_path}")
                    string(MD5 _source_key "${_relative_path}")
                    set(_corona_source_${_source_key} "${_python_source}/${_relative}")
                endforeach()
            endif()
        else()
            if(EXISTS "${_corona_output}/CabbageEditor/${_entry}")
                list(APPEND _corona_payload "CabbageEditor/${_entry}")
            elseif(EXISTS "${_python_source}/${_entry}")
                set(_relative_path "CabbageEditor/${_entry}")
                list(APPEND _corona_payload "${_relative_path}")
                string(MD5 _source_key "${_relative_path}")
                set(_corona_source_${_source_key} "${_python_source}/${_entry}")
            else()
                message(FATAL_ERROR
                    "[Corona:Player] Player Python file is missing: ${_entry}")
            endif()
        endif()
    endforeach()
endif()

# The neutral shell is emitted by the runtime, not by the exporting game.
file(GLOB_RECURSE _web_files LIST_DIRECTORIES false
    RELATIVE "${_corona_template}/web"
    "${_corona_template}/web/*")
foreach(_relative IN LISTS _web_files)
    list(APPEND _corona_payload "web/${_relative}")
    string(MD5 _source_key "web/${_relative}")
    set(_corona_source_${_source_key} "${_corona_template}/web/${_relative}")
endforeach()

if(NOT _corona_payload)
    message(FATAL_ERROR "[Corona:Player] No runtime files matched the player whitelist")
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

set(_corona_dest_dirs)
foreach(_relative IN LISTS _corona_payload)
    get_filename_component(_relative_dir "${_relative}" DIRECTORY)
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
    if(_relative_dir)
        set(_target_dir "${_corona_dest}/${_relative_dir}")
    else()
        set(_target_dir "${_corona_dest}")
    endif()
    if(_absolute_files)
        file(INSTALL DESTINATION "${_target_dir}" TYPE FILE FILES ${_absolute_files})
    endif()
endforeach()

if(UNIX AND NOT APPLE AND EXISTS "${_corona_dest}/chrome-sandbox")
    file(CHMOD "${_corona_dest}/chrome-sandbox"
        PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE
                    GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
endif()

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
    string(MD5 _source_key "${_relative}")
    if(_relative IN_LIST _corona_preinstalled)
        set(_source "${_corona_dest}/${_relative}")
    elseif(DEFINED _corona_source_${_source_key})
        set(_source "${_corona_source_${_source_key}}")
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

if(_corona_platform STREQUAL "windows-x64")
    set(_corona_launcher_hint "启动游戏.cmd")
elseif(_corona_platform MATCHES "^macos-")
    set(_corona_launcher_hint "启动游戏.command")
else()
    set(_corona_launcher_hint "启动游戏.sh")
endif()
file(WRITE "${_corona_dest}/README-运行说明.txt"
    "CoronaEngine Player Runtime\n"
    "\n"
    "这是由 export_game.py 组合进游戏包的引擎运行时，不能单独启动游戏。\n"
    "请从游戏包根目录运行【${_corona_launcher_hint}】。\n"
    "游戏存档和日志位于用户数据目录中的 CoronaEngine/Games/<游戏ID>。\n")

string(CONCAT _corona_manifest
    "{\n"
    "  \"schema\": \"corona.runtime.manifest/1\",\n"
    "  \"product\": \"CoronaEngine Player Runtime\",\n"
    "  \"version\": \"${CORONA_PLAYER_VERSION}\",\n"
    "  \"revision\": \"${CORONA_PLAYER_REVISION}\",\n"
    "  \"platform\": \"${_corona_platform}\",\n"
    "  \"configuration\": \"${CORONA_PLAYER_CONFIG}\",\n"
    "  \"generated_at\": \"${_corona_now}\",\n"
    "  \"file_count\": ${_corona_count},\n"
    "  \"payload_bytes\": ${_corona_payload_bytes},\n"
    "  \"files\": [\n"
    "${_corona_json_files}\n"
    "  ]\n"
    "}\n")
file(WRITE "${_corona_dest}/runtime-manifest.json" "${_corona_manifest}")

message(STATUS
    "[Corona:Player] Installed ${_corona_count} player files "
    "(${_corona_payload_bytes} bytes) to ${_corona_dest}")
