# The scene SDK: the public header is include/CoronaEngine.h, implementation here. The only
# public third-party dependency is ktm.
#
# Packaging status (interim, "ship the engine's runtime alongside"):
#   corona_sdk is a STATIC library that links the engine privately. A static archive cannot carry
#   those objects to a consumer, so the installed package only provides the SDK archive, the
#   headers and a config that points at both. A consumer must also link the engine's libraries
#   and ship the runtime DLLs (Vision/Ocarina/Horizon/FFmpeg/Slang). Making the SDK self-contained
#   needs the engine's services to become instance-scoped first.
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# The public header includes <ktm/ktm.h>. Expose the vendored header-only library through
# a private imported target: install(EXPORT) may reference imported targets by name, and
# the installed package config recreates this target against the bundled headers. That
# keeps the installed SDK independent of an externally installed ktm package.
if(NOT TARGET corona::vendor::ktm)
    add_library(corona::vendor::ktm INTERFACE IMPORTED GLOBAL)
    set_target_properties(corona::vendor::ktm PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${CORONA_THIRD_PARTY_DIR}/ktm"
        INTERFACE_COMPILE_FEATURES "cxx_std_17"
    )
endif()

option(CORONA_SDK_SHARED "Build the scene SDK as one shared library (runtime linked in)" OFF)

if(CORONA_SDK_SHARED)
    add_library(corona_sdk SHARED
        ${PROJECT_SOURCE_DIR}/include/CoronaEngine.h
        types.cpp
        engine.cpp
        scene.cpp
        camera.cpp
        audio.cpp
        scene_state.h
    )
    set_target_properties(corona_sdk PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
    # 场景专用装配：SDK 只启动场景系统，DLL 不依赖 CEF / Python。
    target_compile_definitions(corona_sdk PRIVATE CORONA_SDK_SCENE_RUNTIME=1)
else()
    add_library(corona_sdk STATIC
        ${PROJECT_SOURCE_DIR}/include/CoronaEngine.h
        types.cpp
        engine.cpp
        scene.cpp
        camera.cpp
        audio.cpp
        scene_state.h
    )
endif()

add_library(corona::sdk ALIAS corona_sdk)
set_target_properties(corona_sdk PROPERTIES EXPORT_NAME sdk)

# 完整宿主的静态 SDK：app（带 UI/Script/Network）与桥接层用它。与 CORONA_SDK_SHARED 无关，
# 始终以静态 + 完整运行时装配，避免把场景专用 DLL 塞给需要 UI 的宿主。
add_library(corona_sdk_full STATIC
    ${PROJECT_SOURCE_DIR}/include/CoronaEngine.h
    types.cpp
    engine.cpp
    scene.cpp
    camera.cpp
    audio.cpp
    scene_state.h
)
add_library(corona::sdk_full ALIAS corona_sdk_full)
target_include_directories(corona_sdk_full PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>)
target_link_libraries(corona_sdk_full
    PUBLIC ktm::ktm
    PRIVATE CoronaEngine
)
target_compile_features(corona_sdk_full PUBLIC cxx_std_20)


target_include_directories(corona_sdk PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_link_libraries(corona_sdk
    PUBLIC corona::vendor::ktm
    PRIVATE CoronaEngine
)

target_compile_features(corona_sdk PUBLIC cxx_std_20)

if(CORONA_SDK_SHARED)
    install(TARGETS corona_sdk EXPORT corona-sdk-targets
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT corona-sdk
            LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT corona-sdk
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT corona-sdk)
    # One generated targets file replaces the hand-written imported target for the shared
    # shape. A STATIC SDK cannot be exported: its PRIVATE link to CoronaEngine becomes part
    # of the link interface, which would require exporting the whole engine.
    install(EXPORT corona-sdk-targets
            FILE corona-sdk-targets.cmake
            NAMESPACE corona::
            DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/corona-sdk
            COMPONENT corona-sdk)
else()
    install(TARGETS corona_sdk
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT corona-sdk
            LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT corona-sdk
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT corona-sdk)
endif()

# The only public third-party header, bundled with the SDK so the package is
# self-contained (the generated target links corona::vendor::ktm).
install(DIRECTORY "${CORONA_THIRD_PARTY_DIR}/ktm/ktm"
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        COMPONENT corona-sdk)

if(CORONA_SDK_SHARED)
    # 运行时动态加载的插件（vision 反噪/滤镜等）不在导入表里，依赖扫描看不到；
    # 先从构建的运行时目录收进来，排除 UI/Script 的重型运行时。这个目录可能同时
    # 留有旧版 Horizon/FFmpeg 的副本，因此后面的 TARGET_RUNTIME_DLLS 和 FFmpeg
    # 安装必须放在它之后，用当前依赖树里的版本覆盖同名文件。
    install(DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/"
            DESTINATION ${CMAKE_INSTALL_BINDIR}
            COMPONENT corona-sdk
            FILES_MATCHING
            PATTERN "*.dll"
            PATTERN "libcef.dll" EXCLUDE
            PATTERN "chrome_elf.dll" EXCLUDE
            PATTERN "python313.dll" EXCLUDE
            PATTERN "slang-llvm.dll" EXCLUDE
            PATTERN "vision-integrator-*.dll" EXCLUDE
            PATTERN "vision-denoiser-*.dll" EXCLUDE
            PATTERN "vision-framebuffer-*.dll" EXCLUDE
            PATTERN "vision-spectrum-*.dll" EXCLUDE
            PATTERN "vision-material-*.dll" EXCLUDE
            PATTERN "vision-light*.dll" EXCLUDE
            PATTERN "vision-main*.dll" EXCLUDE)

    # The compute backend is a MODULE loaded by name, so it is not part of
    # TARGET_RUNTIME_DLLS. Take the current module from its target instead of the
    # build runtime directory (which may still hold a previous Horizon build).
    if(TARGET Horizon::ocarina-backend-vulkan-compute)
        install(FILES "$<TARGET_FILE:Horizon::ocarina-backend-vulkan-compute>"
                DESTINATION ${CMAKE_INSTALL_BINDIR}
                COMPONENT corona-sdk)
        # Slang's builtin modules live beside the backend; ocarina resolves them
        # relative to its own directory at runtime.
        install(DIRECTORY "$<TARGET_FILE_DIR:Horizon::ocarina-backend-vulkan-compute>/slang/"
                DESTINATION ${CMAKE_INSTALL_BINDIR}/slang
                COMPONENT corona-sdk)
    endif()

    # Direct and transitive shared-library dependencies (Slang, Ocarina, the
    # scene runtime modules). Installed last so their versions win over any stale
    # copies collected from the build runtime directory above.
    install(FILES $<TARGET_RUNTIME_DLLS:corona_sdk>
            DESTINATION ${CMAKE_INSTALL_BINDIR}
            COMPONENT corona-sdk OPTIONAL)
    # FFmpeg 以间接方式进入，$<TARGET_RUNTIME_DLLS> 不会列出它；按 SDK 的 bin 目录随包发布。
    if(DEFINED ffmpeg_BIN_DIRS_RELWITHDEBINFO)
        file(GLOB _corona_ffmpeg_dlls
             "${ffmpeg_BIN_DIRS_RELWITHDEBINFO}/avcodec-*.dll"
             "${ffmpeg_BIN_DIRS_RELWITHDEBINFO}/avformat-*.dll"
             "${ffmpeg_BIN_DIRS_RELWITHDEBINFO}/avutil-*.dll"
             "${ffmpeg_BIN_DIRS_RELWITHDEBINFO}/swscale-*.dll"
             "${ffmpeg_BIN_DIRS_RELWITHDEBINFO}/swresample-*.dll")
        if(_corona_ffmpeg_dlls)
            install(FILES ${_corona_ffmpeg_dlls}
                    DESTINATION ${CMAKE_INSTALL_BINDIR}
                    COMPONENT corona-sdk)
        endif()
    endif()

    # 符号单独成一个组件：运行包不背 400MB 的 PDB，调试时按需发布。
    install(FILES $<TARGET_PDB_FILE:corona_sdk>
            DESTINATION ${CMAKE_INSTALL_BINDIR}
            COMPONENT corona-sdk-symbols OPTIONAL)
endif()
install(FILES ${PROJECT_SOURCE_DIR}/include/CoronaEngine.h
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        COMPONENT corona-sdk)
configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/corona-sdk-config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/corona-sdk-config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/corona-sdk)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/corona-sdk-config-version.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMinorVersion)
install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/corona-sdk-config.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/corona-sdk-config-version.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/corona-sdk
        COMPONENT corona-sdk)

message(STATUS "[CoronaSDK] Scene SDK target configured")

if(CORONA_SDK_SHARED)
    message(STATUS "[CoronaSDK] Installing a self-contained shared SDK package")
else()
    message(STATUS
        "[CoronaSDK] Installing the interim static SDK (not self-contained). "
        "Configure with -DCORONA_SDK_SHARED=ON to build a distributable SDK package.")
endif()
