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
add_subdirectory(services/host_services) # signal mailbox, input queue, host commands

# 资源导入 / 缓存库（头文件与实现在 src/resource/）。各 system 都链接它，
# 所以必须在系统模块之前定义。
add_subdirectory(resource)

message(STATUS "[CoronaEngine] Discovering system modules...")

file(GLOB _CORONA_SYSTEM_DIRS LIST_DIRECTORIES true
        "${CMAKE_CURRENT_SOURCE_DIR}/systems/*")

foreach (_system_dir IN LISTS _CORONA_SYSTEM_DIRS)
    if (IS_DIRECTORY "${_system_dir}")
        get_filename_component(_system_name "${_system_dir}" NAME)

        if (EXISTS "${_system_dir}/CMakeLists.txt")
            add_subdirectory("systems/${_system_name}")
        else ()
            message(WARNING "[CoronaEngine] System '${_system_name}' has no CMakeLists.txt, skipping")
        endif ()
    endif ()
endforeach ()

unset(_CORONA_SYSTEM_DIRS)
unset(_system_dir)
unset(_system_name)

# Host modules are not core systems: UI is built only with CEF, and the script
# module is built by the host with Python enabled.
if(CORONA_ENABLE_CEF)
    add_subdirectory(host/ui)
endif()
if(CORONA_ENABLE_PYTHON)
    add_subdirectory(host/script)
endif()


# ==============================================================================
# CoronaEngine 核心库
# ==============================================================================
add_library(CoronaEngine STATIC
    core/scene_runtime.cpp
    core/runtime_support.cpp
    core/engine_extensions.cpp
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
)

if(TARGET corona_display_system_shaders)
    add_dependencies(CoronaEngine corona_display_system_shaders)
endif()

if(TARGET corona_optics_system_shaders)
    add_dependencies(CoronaEngine corona_optics_system_shaders)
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

# Optional host modules (UI/script) link their own archives from the host target;
# the core library only links core systems.
target_link_libraries(CoronaEngine PUBLIC ${_corona_core_links})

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

add_subdirectory(host/plugin_host)  # Host-side plugin loader and C ABI services
add_subdirectory(vision)            # Register runtime plugins before SDK packaging
add_subdirectory(sdk)               # Scene SDK (public header: include/CoronaEngineC.h)
add_subdirectory(host/scene_bridge)       # dynamic bridge over the scene SDK
add_subdirectory(host/editor_bridge)      # editor-only dynamic operations

# ==============================================================================
# CoronaEngine 主程序（原 examples/engine）：入口在 src/host/main.cpp，启动配置在
# src/host/startup_config.*，Windows 清单在 build_tools/manifests/。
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
