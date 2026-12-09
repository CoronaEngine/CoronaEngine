# ==============================================================================
# CoronaEngine - Main Engine Example
#
# 这是 CoronaEngine 的主要可执行程序，演示完整的引擎初始化和运行流程
# ==============================================================================

corona_add_example(
    NAME corona_engine
    SOURCES main.cpp startup_config.cpp
    COPY_ASSETS
)

if(MSVC)
    target_sources(corona_engine PRIVATE runtime.manifest)
endif()

if(CORONA_ENABLE_CEF AND DEFINED CEF_INCLUDE_DIR)
    # main() loads the CEF library before the first CEF call on macOS; the wrapper
    # header lives in the CEF package rather than in the engine's own include tree.
    target_include_directories(corona_engine PRIVATE ${CEF_INCLUDE_DIR})
endif()

set(CORONA_ENGINE_RUNTIME_DIR "" CACHE PATH
    "Optional short output directory for CoronaEngine and its runtime files")
if(CORONA_ENGINE_RUNTIME_DIR)
    set_target_properties(corona_engine PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CORONA_ENGINE_RUNTIME_DIR}")
endif()

# 链接时间：宿主只走 SDK 入口（SDK 私有链接 CoronaEngine，进程级服务由它持有）。
target_link_libraries(corona_engine PRIVATE
    corona::sdk_full
    corona::sdk_bridge
    corona::engine
    nlohmann_json::nlohmann_json
)

add_custom_target(corona_engine_startup_config
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:corona_engine>"
    COMMAND ${CMAKE_COMMAND}
        "-DSTARTUP_CONFIG_SOURCE=${PROJECT_SOURCE_DIR}/CoronaEngine.default.json"
        "-DSTARTUP_CONFIG_DESTINATION=$<TARGET_FILE_DIR:corona_engine>/CoronaEngine.json"
        -P "${CORONA_BUILD_TOOLS_DIR}/cmake/corona_seed_startup_config.cmake"
    VERBATIM
)
add_dependencies(corona_engine corona_engine_startup_config)

# Dynamically loaded MODULE libraries are absent from TARGET_RUNTIME_DLLS
# of the executable. Deploy them and their dependencies explicitly.
get_property(_vision_plugins GLOBAL PROPERTY CORONA_VISION_PLUGIN_TARGETS)
if(NOT TARGET ocarina-backend-vulkan-compute)
    message(FATAL_ERROR "Vision requires the Ocarina Vulkan compute backend (Vulkan SDK and Slang).")
endif()
list(APPEND _vision_plugins ocarina-backend-vulkan-compute)
add_custom_target(corona_engine_vision_runtime
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:corona_engine>"
    DEPENDS ${_vision_plugins} copy_slang_headers
)
# Old modules in either search directory can still be loaded by name after an incremental build.
foreach(_sensor IN ITEMS pinhole realistic)
    set(_retired_module "${CMAKE_SHARED_MODULE_PREFIX}vision-sensor-${_sensor}${CMAKE_SHARED_MODULE_SUFFIX}")
    add_custom_command(TARGET corona_engine_vision_runtime POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -f
            "$<TARGET_FILE_DIR:vision-sensor-thin_lens>/${_retired_module}"
            "$<TARGET_FILE_DIR:corona_engine>/${_retired_module}"
        VERBATIM
    )
endforeach()
foreach(_plugin IN LISTS _vision_plugins)
    add_custom_command(TARGET corona_engine_vision_runtime POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:${_plugin}>" $<TARGET_RUNTIME_DLLS:${_plugin}>
            "$<TARGET_FILE_DIR:corona_engine>"
        COMMAND_EXPAND_LISTS VERBATIM
    )
endforeach()
add_custom_command(TARGET corona_engine_vision_runtime POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "$<TARGET_FILE_DIR:ocarina-backend-vulkan-compute>/slang"
        "$<TARGET_FILE_DIR:corona_engine>/slang"
    VERBATIM
)
add_dependencies(corona_engine corona_engine_vision_runtime)

add_custom_command(TARGET corona_engine POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E rm -f
            "$<TARGET_FILE_DIR:corona_engine>/cef_subprocess.exe"
    VERBATIM
)

# corona_add_example() already installs the CEF payload through
# corona_install_runtime_deps(), so calling corona_install_cef_runtime() here as
# well put the same copy in this target's post-build script twice.
#
# FFmpeg still needs the explicit call: its ABI-versioned DLLs are UNKNOWN
# IMPORTED targets reached through a private link chain, which
# corona_copy_runtime_files cannot resolve, so $<TARGET_RUNTIME_DLLS> is the only
# way to find them.
corona_copy_target_runtime_dlls(corona_engine)
if(CORONA_RESOURCE_HAVE_FFMPEG AND COMMAND corona_resource_copy_runtime_dlls)
    corona_resource_copy_runtime_dlls(corona_engine)
endif()