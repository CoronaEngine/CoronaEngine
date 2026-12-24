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
    if(_corona_platform MATCHES "^macos-" AND _relative STREQUAL "corona_engine")
        # macOS launches the host from corona_engine.app/Contents/MacOS. The
        # raw build-tree executable is neither bundle-aware nor needed.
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

# The C ABI bridge is built by the tests family, so it may live in a sibling
# build directory. Include it when one matching the current configuration is
# found; its absence is not an error.
set(_corona_bridge_source "")
if(CORONA_EDITOR_PACKAGE_PYTHON_BRIDGE)
    if(_corona_platform STREQUAL "windows-x64")
        set(_corona_bridge_name "corona_python_bridge.dll")
    elseif(_corona_platform MATCHES "^macos-")
        set(_corona_bridge_name "libcorona_python_bridge.dylib")
    else()
        set(_corona_bridge_name "libcorona_python_bridge.so")
    endif()
    set(_corona_bridge_candidates
        "${CORONA_EDITOR_BINARY_DIR}/tests/examples/python_bridge/${CORONA_EDITOR_CONFIG}/${_corona_bridge_name}")
    file(GLOB _corona_bridge_found LIST_DIRECTORIES false
        "${CORONA_EDITOR_SOURCE_DIR}/build/tests/*/tests/examples/python_bridge/${CORONA_EDITOR_CONFIG}/${_corona_bridge_name}"
        "${CORONA_EDITOR_SOURCE_DIR}/build/examples/*/tests/examples/python_bridge/${CORONA_EDITOR_CONFIG}/${_corona_bridge_name}")
    list(APPEND _corona_bridge_candidates ${_corona_bridge_found})

    set(_corona_bridge_time 0)
    foreach(_candidate IN LISTS _corona_bridge_candidates)
        if(EXISTS "${_candidate}" AND NOT IS_DIRECTORY "${_candidate}")
            file(TIMESTAMP "${_candidate}" _candidate_time "%Y%m%d%H%M%S" UTC)
            if(_candidate_time GREATER _corona_bridge_time)
                set(_corona_bridge_time "${_candidate_time}")
                set(_corona_bridge_source "${_candidate}")
            endif()
        endif()
    endforeach()
    if(_corona_bridge_source)
        list(APPEND _corona_payload "${_corona_bridge_name}")
        message(STATUS "[Corona:Package] Python bridge: ${_corona_bridge_source}")
    else()
        message(STATUS
            "[Corona:Package] ${_corona_bridge_name} not found for config "
            "${CORONA_EDITOR_CONFIG}; the package will not include the Python C bridge")
    endif()
endif()

list(REMOVE_DUPLICATES _corona_payload)
list(SORT _corona_payload COMPARE STRING CASE INSENSITIVE)

# Native targets were installed with rewritten search paths before this script.
# Leave those files intact and hash the installed copies in the manifest.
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
        if(DEFINED _corona_bridge_name AND _relative STREQUAL _corona_bridge_name AND _corona_bridge_source)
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
    if(_relative IN_LIST _corona_preinstalled)
        set(_source "${_corona_dest}/${_relative}")
    elseif(DEFINED _corona_bridge_name AND _relative STREQUAL _corona_bridge_name AND _corona_bridge_source)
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
        "  3. 首次启动会在目录下生成 logs/ 与 CEF 用户数据目录，属正常现象。\n"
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
