# ==============================================================================
# corona_player_install.cmake
#
# Install the host and the selected plugin payloads for player.
include("${CORONA_BUILD_TOOLS_DIR}/cmake/corona_runtime_common.cmake")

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

corona_runtime_collect_plugins(player)

# The neutral shell is emitted by the runtime, not by the exporting game.
file(GLOB_RECURSE _web_files LIST_DIRECTORIES false
    RELATIVE "${_corona_template}/web" "${_corona_template}/web/*")
foreach(_relative IN LISTS _web_files)
    corona_package_file("web/${_relative}" "${_corona_template}/web/${_relative}")
endforeach()

corona_runtime_finalize_payload()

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
    "  \"plugins\": ${_corona_plugins_json},\n"
    "  \"files\": [\n"
    "${_corona_json_files}\n"
    "  ]\n"
    "}\n")
file(WRITE "${_corona_dest}/runtime-manifest.json" "${_corona_manifest}")

message(STATUS
    "[Corona:Player] Installed ${_corona_count} player files "
    "(${_corona_payload_bytes} bytes) to ${_corona_dest}")
