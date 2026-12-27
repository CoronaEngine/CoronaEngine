# ==============================================================================
# corona_engine_app.cmake
#
# Purpose:
#   Build the CoronaEngine host application (`corona_engine`). The entry point is
#   src/host/main.cpp; the startup configuration is the small, separately testable
#   unit at src/host/startup_config.*, and the Windows application manifest is a build
#   input under build_tools/manifests/.
#
#   Keeping the target definition here follows the repository convention that the
#   root CMakeLists is only an entry point and the build implementation lives in
#   build_tools/.
#
# Usage (from src/CMakeLists.txt):
#   include(corona_engine_app)
#   corona_add_engine_app(SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
#
#   The caller decides whether the app is built at all; the existing
#   BUILD_CORONA_EXAMPLES switch gates it (dev.py examples family).
# ==============================================================================

include_guard(GLOBAL)
include(CMakeParseArguments)

# Install the native engine runtime with relocatable library search paths.
# Windows keeps its existing DLL collection paths in the install-time scripts
# and SDK rules; macOS installs the host into a .app bundle and ships the
# Mach-O dynamic libraries beside the bundle.
function(corona_install_native_engine_runtime component)
    if(NOT UNIX)
        return()
    endif()
    if(NOT TARGET corona_engine)
        message(FATAL_ERROR "corona_install_native_engine_runtime requires corona_engine")
    endif()

    if(APPLE)
        # The executable lives at corona_engine.app/Contents/MacOS, three
        # directories below the package root that holds the dylibs.
        set(_corona_engine_install_destination "corona_engine.app/Contents/MacOS")
        set(_corona_library_rpath "@loader_path")
        set(_corona_engine_rpath "@loader_path/../../..")
        set(_corona_horizon_patterns
            "${CORONA_HORIZON_PACKAGE_PREFIX}/lib/*.dylib"
            "${CORONA_HORIZON_PACKAGE_PREFIX}/lib/horizon/slang/lib/*.dylib")
    else()
        set(_corona_engine_install_destination .)
        set(_corona_library_rpath "$ORIGIN")
        set(_corona_engine_rpath "$ORIGIN")
        set(_corona_horizon_patterns
            "${CORONA_HORIZON_PACKAGE_PREFIX}/lib/*.so*"
            "${CORONA_HORIZON_PACKAGE_PREFIX}/lib/horizon/slang/lib/*.so*")
    endif()

    set_target_properties(corona_engine PROPERTIES INSTALL_RPATH "${_corona_engine_rpath}")
    install(TARGETS corona_engine RUNTIME DESTINATION "${_corona_engine_install_destination}" COMPONENT ${component})

    get_property(_vision_plugins GLOBAL PROPERTY CORONA_VISION_PLUGIN_TARGETS)
    set(_runtime_targets
        corona-gpu-runtime
        vision-base
        vision-integrator-ReSTIR
        ${_vision_plugins})
    foreach(_runtime_target IN LISTS _runtime_targets)
        if(NOT TARGET ${_runtime_target})
            continue()
        endif()
        get_target_property(_runtime_type ${_runtime_target} TYPE)
        if(NOT _runtime_type STREQUAL "SHARED_LIBRARY"
           AND NOT _runtime_type STREQUAL "MODULE_LIBRARY")
            continue()
        endif()
        set_target_properties(${_runtime_target} PROPERTIES INSTALL_RPATH "${_corona_library_rpath}")
        install(TARGETS ${_runtime_target}
            RUNTIME DESTINATION . LIBRARY DESTINATION . COMPONENT ${component})
    endforeach()

    # The standalone Horizon package supplies prebuilt shared libraries and the
    # Slang runtime. Ship them beside the engine/bundle so @loader_path or
    # $ORIGIN resolves everything.
    if(CORONA_HORIZON_PACKAGE_PREFIX)
        file(GLOB _horizon_runtime LIST_DIRECTORIES false ${_corona_horizon_patterns})
        if(_horizon_runtime)
            install(FILES ${_horizon_runtime} DESTINATION . COMPONENT ${component})
        endif()
    endif()
    if(APPLE AND TARGET Vulkan::Loader)
        # The in-tree loader is built as libvulkan.1.4.350.dylib, while its
        # install name and all consumers use @rpath/libvulkan.1.dylib.
        install(FILES "$<TARGET_FILE:Vulkan::Loader>"
            DESTINATION . RENAME "libvulkan.1.dylib" COMPONENT ${component})
    endif()
endfunction()

function(corona_add_engine_app)
    set(oneValueArgs SOURCE_DIR)
    cmake_parse_arguments(APP "" "${oneValueArgs}" "" ${ARGN})

    if(NOT APP_SOURCE_DIR)
        message(FATAL_ERROR "corona_add_engine_app requires SOURCE_DIR")
    endif()

    if(BUILD_CORONA_EDITOR)
        set(_corona_host_composition "${APP_SOURCE_DIR}/host/editor_modules.cpp")
    else()
        set(_corona_host_composition "${APP_SOURCE_DIR}/host/player_modules.cpp")
    endif()

    corona_add_host_program(
        NAME corona_engine
        SOURCES
            "${APP_SOURCE_DIR}/host/main.cpp"
            "${APP_SOURCE_DIR}/host/startup_config.cpp"
            "${APP_SOURCE_DIR}/host/host_dynamic.cpp"
            "${APP_SOURCE_DIR}/host/host_modules.cpp"
            "${_corona_host_composition}"
        COPY_ASSETS
    )
    unset(_corona_host_composition)

    if(MSVC)
        # longPathAware: let the Win32 file APIs accept paths beyond MAX_PATH.
        target_sources(corona_engine PRIVATE
            "${CORONA_BUILD_TOOLS_DIR}/manifests/runtime.manifest")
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
        corona::scene_bridge
        corona::engine
        corona::reflection
        corona::host::plugin_host
        nlohmann_json::nlohmann_json
    )
    if(CORONA_ENABLE_UI)
        target_link_libraries(corona_engine PRIVATE corona::system::ui)
    endif()
    if(CORONA_ENABLE_CEF)
        target_link_libraries(corona_engine PRIVATE corona::html)
        corona_install_cef_runtime(corona_engine)
    endif()
    target_compile_definitions(corona_engine PRIVATE
        CORONA_ENABLE_UI=$<BOOL:${CORONA_ENABLE_UI}>
        CORONA_ENABLE_CEF=$<BOOL:${CORONA_ENABLE_CEF}>
    )

    set(_corona_startup_plugin_args)
    if(CORONA_ENABLE_PYTHON AND TARGET corona_python_plugin)
        list(APPEND _corona_startup_plugin_args
            "-DPLUGIN_ARGS=name=python,path=plugins/python/corona_python_plugin")
    endif()
    add_custom_target(corona_engine_startup_config
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:corona_engine>"
        COMMAND ${CMAKE_COMMAND}
            "-DSTARTUP_CONFIG_SOURCE=${PROJECT_SOURCE_DIR}/CoronaEngine.default.json"
            "-DSTARTUP_CONFIG_DESTINATION=$<TARGET_FILE_DIR:corona_engine>/CoronaEngine.json"
            "-DPYTHON_EXECUTABLE=${Python_EXECUTABLE}"
            ${_corona_startup_plugin_args}
            -P "${CORONA_BUILD_TOOLS_DIR}/cmake/corona_seed_startup_config.cmake"
        VERBATIM
    )
    add_dependencies(corona_engine corona_engine_startup_config)

    if(CORONA_ENABLE_PYTHON AND TARGET corona_python_plugin)
        # The plugin and its runtime are a dynamic module loaded by the host at
        # startup; keep the host link graph free of Python/Script libraries.
        add_dependencies(corona_engine corona_python_plugin)
        add_custom_command(TARGET corona_engine POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory
                "$<TARGET_FILE_DIR:corona_engine>/plugins/python"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "$<TARGET_FILE_DIR:corona_python_plugin>"
                "$<TARGET_FILE_DIR:corona_engine>/plugins/python"
            VERBATIM
        )
    endif()

    # Dynamically loaded MODULE libraries are absent from TARGET_RUNTIME_DLLS
    # of the executable. Deploy them and their dependencies explicitly.
    get_property(_vision_plugins GLOBAL PROPERTY CORONA_VISION_PLUGIN_TARGETS)
    set(_vision_plugin_dependencies)
    foreach(_plugin IN LISTS _vision_plugins)
        get_target_property(_plugin_imported "${_plugin}" IMPORTED)
        if(NOT _plugin_imported)
            list(APPEND _vision_plugin_dependencies "${_plugin}")
        endif()
    endforeach()
    add_custom_target(corona_engine_vision_runtime
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:corona_engine>"
        DEPENDS ${_vision_plugin_dependencies}
    )
    # Old modules in either search directory can still be loaded by name after an incremental build.
    foreach(_library IN ITEMS vision-UI vision-window)
        set(_retired_library "${CMAKE_SHARED_LIBRARY_PREFIX}${_library}${CMAKE_SHARED_LIBRARY_SUFFIX}")
        add_custom_command(TARGET corona_engine_vision_runtime POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:vision-base>/${_retired_library}"
                "$<TARGET_FILE_DIR:corona_engine>/${_retired_library}"
            VERBATIM
        )
    endforeach()
    foreach(_sensor IN ITEMS pinhole realistic)
        set(_retired_module "${CMAKE_SHARED_MODULE_PREFIX}vision-sensor-${_sensor}${CMAKE_SHARED_MODULE_SUFFIX}")
        add_custom_command(TARGET corona_engine_vision_runtime POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:vision-sensor-thin_lens>/${_retired_module}"
                "$<TARGET_FILE_DIR:corona_engine>/${_retired_module}"
            VERBATIM
        )
    endforeach()
    foreach(_filter IN ITEMS box triangle gaussian sinc mitchell)
        set(_retired_module "${CMAKE_SHARED_MODULE_PREFIX}vision-filter-${_filter}${CMAKE_SHARED_MODULE_SUFFIX}")
        add_custom_command(TARGET corona_engine_vision_runtime POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:vision-sensor-thin_lens>/${_retired_module}"
                "$<TARGET_FILE_DIR:corona_engine>/${_retired_module}"
            VERBATIM
        )
    endforeach()
    set(_retired_module "${CMAKE_SHARED_MODULE_PREFIX}vision-tonemapper-impl${CMAKE_SHARED_MODULE_SUFFIX}")
    add_custom_command(TARGET corona_engine_vision_runtime POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -f
            "$<TARGET_FILE_DIR:vision-sensor-thin_lens>/${_retired_module}"
            "$<TARGET_FILE_DIR:corona_engine>/${_retired_module}"
        VERBATIM
    )
    foreach(_warper IN ITEMS alias alias2d)
        set(_retired_module "${CMAKE_SHARED_MODULE_PREFIX}vision-warper-${_warper}${CMAKE_SHARED_MODULE_SUFFIX}")
        add_custom_command(TARGET corona_engine_vision_runtime POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:vision-sensor-thin_lens>/${_retired_module}"
                "$<TARGET_FILE_DIR:corona_engine>/${_retired_module}"
            VERBATIM
        )
    endforeach()
    foreach(_plugin IN LISTS _vision_plugins)
        get_target_property(_plugin_imported "${_plugin}" IMPORTED)
        if(_plugin_imported)
            set(_plugin_runtime_dlls)
        else()
            set(_plugin_runtime_dlls "$<TARGET_RUNTIME_DLLS:${_plugin}>")
        endif()
        add_custom_command(TARGET corona_engine_vision_runtime POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:${_plugin}>" ${_plugin_runtime_dlls}
                "$<TARGET_FILE_DIR:corona_engine>"
            COMMAND_EXPAND_LISTS VERBATIM
        )
    endforeach()
    if(CORONA_ENABLE_DIRECTL)
        corona_stage_directl_runtime(corona_engine_vision_runtime corona_engine)
    endif()
    # corona_add_host_program already deploys the installed Horizon Slang
    # builtins beside the executable via horizon_install_runtime_deps().
    add_dependencies(corona_engine corona_engine_vision_runtime)

    add_custom_command(TARGET corona_engine POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:corona_engine>/cef_subprocess.exe"
        VERBATIM
    )

    # FFmpeg still needs the explicit call: its ABI-versioned DLLs are UNKNOWN
    # IMPORTED targets reached through a private link chain, which
    # corona_copy_runtime_files cannot resolve, so $<TARGET_RUNTIME_DLLS> is the only
    # way to find them.
    corona_copy_target_runtime_dlls(corona_engine)
    if(CORONA_RESOURCE_HAVE_FFMPEG AND COMMAND corona_resource_copy_runtime_dlls)
        corona_resource_copy_runtime_dlls(corona_engine)
    endif()
endfunction()
