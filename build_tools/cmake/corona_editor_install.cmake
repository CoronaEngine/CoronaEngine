# ==============================================================================
# corona_editor_install.cmake
#
# Install the host and the selected plugin payloads for editor.
set(_corona_output "${CORONA_EDITOR_BUILD_OUTPUT}")
set(_corona_dest "${CMAKE_INSTALL_PREFIX}")
include("${CORONA_BUILD_TOOLS_DIR}/cmake/corona_runtime_common.cmake")

if(NOT IS_DIRECTORY "${_corona_output}")
    message(FATAL_ERROR
        "[Corona:Package] Build output directory not found: ${_corona_output}\n"
        "Build the corona_engine target first, then run the package target.")
endif()
set(_corona_executable "corona_engine${CMAKE_EXECUTABLE_SUFFIX}")
if(DEFINED CORONA_EDITOR_EXECUTABLE AND NOT CORONA_EDITOR_EXECUTABLE STREQUAL "")
    set(_corona_executable "${CORONA_EDITOR_EXECUTABLE}")
endif()
set(_corona_platform "windows-x64")
if(DEFINED CORONA_EDITOR_PLATFORM AND NOT CORONA_EDITOR_PLATFORM STREQUAL "")
    set(_corona_platform "${CORONA_EDITOR_PLATFORM}")
endif()
if(NOT EXISTS "${_corona_output}/${_corona_executable}")
    message(FATAL_ERROR
        "[Corona:Package] ${_corona_executable} not found in ${_corona_output}; "
        "build the corona_engine target first.")
endif()

# ------------------------------------------------------------------------------
corona_runtime_collect_plugins(editor)

corona_runtime_finalize_payload()
math(EXPR _corona_file_count "${_corona_count} + 3")

file(WRITE "${_corona_dest}/VERSION.txt"
    "product: Corona Engine Editor\n"
    "version: ${CORONA_EDITOR_VERSION}\n"
    "revision: ${CORONA_EDITOR_REVISION}\n"
    "platform: ${_corona_platform}\n"
    "config: ${CORONA_EDITOR_CONFIG}\n"
    "built: ${_corona_now}\n")

if(_corona_platform STREQUAL "windows-x64")
    file(READ "${CORONA_EDITOR_TEMPLATE_DIR}/README-运行说明.txt" _corona_readme)
    file(WRITE "${_corona_dest}/README-运行说明.txt" "${_corona_readme}")

    file(READ "${CORONA_EDITOR_TEMPLATE_DIR}/launch.cmd" _corona_launch)
    string(REPLACE "\r\n" "\n" _corona_launch "${_corona_launch}")
    string(REPLACE "\n" "\r\n" _corona_launch "${_corona_launch}")
    string(ASCII 239 187 191 _corona_bom)
    file(WRITE "${_corona_dest}/启动 Corona Engine.cmd" "${_corona_bom}${_corona_launch}")
elseif(_corona_platform MATCHES "^macos-")
    file(WRITE "${_corona_dest}/README-运行说明.txt"
        "Corona Engine 编辑器 — macOS 运行说明\n"
        "================================================================\n"
        "\n"
        "一、免安装使用（zip）\n"
        "  1. 把整个目录解压到可写位置，保持 corona_engine.app 与同目录运行库的相对位置；\n"
        "  2. 运行 ./启动 Corona Engine.command（或双击），不要在应用包外直接启动裸二进制；\n"
        "  3. .app 通过相对符号链接访问同目录的 CabbageEditor/、plugins/、assets/、slang/，请保留这些链接。\n"
        "\n"
        "二、运行依赖与布局\n"
        "  - 需要 macOS 12 或更新版本、Apple Silicon，以及支持 Vulkan/MoltenVK 的显卡配置；\n"
        "  - 必须保留同目录的 .dylib 运行库、.so 插件目录、CabbageEditor/、plugins/、assets/、slang/、locales/；\n"
        "  - 共享库使用 @loader_path/@rpath 相对查找，应用包可从任意路径解压启动。\n"
        "\n"
        "三、排查\n"
        "  - 启动失败先查看 logs/ 下最新的 *_corona.log；\n"
        "  - 若提示缺少 Vulkan 设备或 MoltenVK，请安装并配置可用的 Vulkan/MoltenVK 运行库。\n")
    file(WRITE "${_corona_dest}/启动 Corona Engine.command"
        "#!/usr/bin/env sh\n"
        "set -eu\n"
        "DIR=$(CDPATH= cd -- \"$(dirname -- \"$0\")\" && pwd)\n"
        "cd \"$DIR\"\n"
        "exec \"$DIR/corona_engine.app/Contents/MacOS/corona_engine\" \"$@\"\n")
    file(CHMOD "${_corona_dest}/启动 Corona Engine.command"
        PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE
                    GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
else()
    file(WRITE "${_corona_dest}/README-运行说明.txt"
        "Corona Engine 编辑器 — 运行说明\n"
        "================================================================\n"
        "\n"
        "一、免安装使用（zip）\n"
        "  1. 把整个目录解压到可写位置；\n"
        "  2. 在终端运行 ./启动 Corona Engine.sh，或直接运行 ./corona_engine；\n"
        "  3. 首次启动会在目录下生成 logs/ 与插件数据目录，属正常现象。\n"
        "\n"
        "二、运行依赖与布局\n"
        "  - 需要支持 Vulkan 1.4 的显卡驱动，以及可用的 X11/Wayland 图形环境；\n"
        "  - 必须保留同目录的 .so 运行库、CabbageEditor/、plugins/、assets/、slang/、locales/；\n"
        "  - 打包内的共享库使用 $ORIGIN 相对 RUNPATH，解压后无需设置 LD_LIBRARY_PATH。\n"
        "\n"
        "三、排查\n"
        "  - 启动失败先查看 logs/ 下最新的 *_corona.log；\n"
        "  - 若提示缺少 Vulkan 1.4 设备，请升级显卡驱动或使用支持 Vulkan 1.4 的软件驱动。\n")
    file(WRITE "${_corona_dest}/启动 Corona Engine.sh"
        "#!/usr/bin/env sh\n"
        "set -eu\n"
        "DIR=$(CDPATH= cd -- \"$(dirname -- \"$0\")\" && pwd)\n"
        "cd \"$DIR\"\n"
        "exec \"$DIR/corona_engine\" \"$@\"\n")
    file(CHMOD "${_corona_dest}/启动 Corona Engine.sh"
        PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE
                    GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
endif()

string(CONCAT _corona_manifest
    "{\n"
    "  \"product\": \"Corona Engine Editor\",\n"
    "  \"version\": \"${CORONA_EDITOR_VERSION}\",\n"
    "  \"revision\": \"${CORONA_EDITOR_REVISION}\",\n"
    "  \"platform\": \"${_corona_platform}\",\n"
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
