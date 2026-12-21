# ==============================================================================
# CoronaEngine - Source Library
#
# 构建引擎核心库和系统模块
# ==============================================================================

# ------------------------------------------------------------------------------
# 自动发现并添加系统模块
# ------------------------------------------------------------------------------
add_subdirectory(kernel)
add_subdirectory(services/dynamic_binding) # runtime dynamic binding core

# 资源导入 / 缓存库（头文件与实现在 src/resource/）。各 system 都链接它，
# 所以必须在系统模块之前定义。
add_subdirectory(resource)

message(STATUS "[CoronaEngine] Discovering system modules...")

file(GLOB _CORONA_SYSTEM_DIRS LIST_DIRECTORIES true
        "${CMAKE_CURRENT_SOURCE_DIR}/systems/*")

foreach (_system_dir IN LISTS _CORONA_SYSTEM_DIRS)
    if (IS_DIRECTORY "${_system_dir}")
        get_filename_component(_system_name "${_system_dir}" NAME)

        # The UI system is built on CEF (Chromium), which ships as a Windows-only
        # binary package. Hosts without CEF build the engine without it instead of
        # failing on headers that cannot exist there.
        if (_system_name STREQUAL "ui" AND NOT CORONA_ENABLE_CEF)
            message(STATUS "[CoronaEngine] Skipping system 'ui' (CEF is disabled)")
        elseif (EXISTS "${_system_dir}/CMakeLists.txt")
            add_subdirectory("systems/${_system_name}")
        else ()
            message(WARNING "[CoronaEngine] System '${_system_name}' has no CMakeLists.txt, skipping")
        endif ()
    endif ()
endforeach ()

unset(_CORONA_SYSTEM_DIRS)
unset(_system_dir)
unset(_system_name)


# ==============================================================================
# CoronaEngine 核心库
# ==============================================================================
add_library(CoronaEngine STATIC
    core/scene_runtime.cpp
    core/runtime_support.cpp
        core/engine.cpp
        core/shared_data_hub.cpp
        ${PROJECT_SOURCE_DIR}/src/core/engine.h
        ${PROJECT_SOURCE_DIR}/src/core/shared_data_hub.h
)

if(UNIX AND NOT APPLE)
    # Display's Linux adapter calls X11 directly. Keep the dependency on the
    # engine link interface as well, so every host/test consumer resolves it.
    find_package(X11 REQUIRED)
    target_link_libraries(CoronaEngine PUBLIC "${X11_X11_LIB}" X11)
endif()

add_library(corona::engine ALIAS CoronaEngine)

# 设置包含目录：include/ 只有公开的 C ABI 头 CoronaEngineC.h；C++ SDK 头位于
# src/sdk/CoronaEngine.h（树内使用），其余引擎内部头按模块放在 src/ 下。
target_include_directories(CoronaEngine PUBLIC
        ${PROJECT_SOURCE_DIR}/include
        ${PROJECT_SOURCE_DIR}/src
        ${PROJECT_SOURCE_DIR}/src/sdk
)

# CoronaEngine's public system headers include Helicon-generated shader headers.
# Keep those generated roots direct and early for this target so stale transitive
# include roots cannot shadow the system-owned shaders/... paths.
target_include_directories(CoronaEngine BEFORE PUBLIC
        ${CMAKE_BINARY_DIR}/src/systems/display/generated_shaders
        ${CMAKE_BINARY_DIR}/src/systems/optics/generated_shaders
        ${CMAKE_BINARY_DIR}/src/systems/ui/generated_shaders
)

if(TARGET corona_display_system_shaders)
    add_dependencies(CoronaEngine corona_display_system_shaders)
endif()

if(TARGET corona_optics_system_shaders)
    add_dependencies(CoronaEngine corona_optics_system_shaders)
endif()

if(TARGET corona_ui_system_shaders)
    add_dependencies(CoronaEngine corona_ui_system_shaders)
endif()

# 链接依赖
set(_corona_core_links
        corona::engine::kernel
        # engine.cpp 直接构造 / 注册 ResourceManager 的 parser，因此显式依赖资源库，
        # 而不是只靠各 system 的传递依赖。
        corona::resource::manager
        corona::system::acoustics
        corona::system::optics
        corona::system::mechanics
        corona::system::geometry
        corona::system::display
        corona::system::network)

# Script and UI reference each other across their archives: the Python module entry
# (PyInit_CoronaEngine) binds UI's CEF transport, and the script library imports that
# entry. The nanobind runtime they both call into has to sit in the same group, or it
# is scanned before the archives that need it. MSVC's linker resolves a cycle
# regardless of archive order; GNU ld scans each archive once. RESCAN makes the linker
# revisit the group until it settles.
#
# CMake implements RESCAN only for toolchains whose linker supports archive groups.
# ld64 has no --start-group, so Apple loads the same archives in full instead, which
# makes their symbols available whatever order the linker visits them in.
set(_corona_archive_cycle corona::system::script)
if(CORONA_ENABLE_CEF)
    list(APPEND _corona_archive_cycle corona::system::ui)
endif()
list(APPEND _corona_archive_cycle nanobind-static)
if(NOT MSVC AND NOT APPLE)
    # The UI system publishes its frames through Display's default-surface registry,
    # and Display is linked before the group: GNU ld scans an archive once, so the
    # reference would be seen before the definition. Keep both in the same group.
    list(APPEND _corona_archive_cycle corona::system::display)
endif()

if(MSVC)
    # MSVC's linker resolves the cycle whatever the archive order.
    list(APPEND _corona_core_links ${_corona_archive_cycle})
elseif(APPLE)
    # ld64 has no --start-group, so the same archives are loaded in full below.
    list(APPEND _corona_core_links ${_corona_archive_cycle})
    foreach(_corona_cycle_target IN LISTS _corona_archive_cycle)
        target_link_libraries(CoronaEngine PUBLIC
            "-Wl,-force_load,$<TARGET_FILE:${_corona_cycle_target}>")
    endforeach()
else()
    # GNU ld and lld scan an archive once, so the mutually referencing archives sit
    # in one group. The members are linked *only* through the group expression: a
    # plain entry next to it makes CMake emit the archives without their link
    # interface (observed with CMake 4.4), which silently drops SDL, ImGui, CEF and
    # the Python runtime from the executable's link line.
    string(REPLACE ";" "," _corona_cycle_list "${_corona_archive_cycle}")
    list(APPEND _corona_core_links "$<LINK_GROUP:RESCAN,${_corona_cycle_list}>")
endif()

target_link_libraries(CoronaEngine PUBLIC ${_corona_core_links})

unset(_corona_archive_cycle)
unset(_corona_cycle_target)
unset(_corona_cycle_list)

# 设置 C++ 标准
target_compile_features(CoronaEngine PUBLIC cxx_std_20)

# 配置运行时依赖（Python DLLs/PDBs 等）
# 这会将依赖文件列表存储在 CoronaEngine 目标的 INTERFACE_CORONA_RUNTIME_DEPS 属性中
# 供消费者（如 examples）通过 corona_install_runtime_deps() 安装
corona_configure_runtime_deps(CoronaEngine)

# 配置编辑器资源
if (BUILD_CORONA_EDITOR)
    corona_configure_corona_editor(CoronaEngine)
endif ()

add_subdirectory(vision)            # Register runtime plugins before SDK packaging
add_subdirectory(sdk)               # Scene SDK (public header: include/CoronaEngineC.h)
add_subdirectory(sdk_bridge)       # CEF dynamic bridge over the scene SDK

# ==============================================================================
# CoronaEngine 主程序（原 examples/engine）：入口在 src/host/main.cpp，启动配置在
# src/startup_config.*，Windows 清单在 build_tools/manifests/。
#
# 目标定义（链接、运行时部署、Vision 插件、启动配置种子）集中在
# build_tools/cmake/corona_engine_app.cmake，保持 src/CMakeLists 只做模块装配。
#
# 构建开关沿用 BUILD_CORONA_EXAMPLES（dev.py 的 examples 家族），避免破坏既有 preset 与 CI；
# 只有该开关打开时才构建宿主程序。
# ==============================================================================
if(BUILD_CORONA_EXAMPLES)
    include(corona_engine_app)
    corona_add_engine_app(SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    # CMake-native distribution packaging: install component `corona-editor`
    # collects the deployed runtime; CPack targets live in corona_packaging.
    include(corona_editor_package)
    corona_install_editor_package()
    # Player runtime: the engine-side product consumed by game export. It is
    # distinct from the editor package and is archived by package-player.
    include(corona_player_package)
    corona_install_player_package()
endif()

message(STATUS "[CoronaEngine] Core engine library configured")
