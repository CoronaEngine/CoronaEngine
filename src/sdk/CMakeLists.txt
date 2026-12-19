# The scene SDK: the public header is include/CoronaEngine.h, implementation here. The only
# public third-party dependency is ktm.
#
# The shared SDK ships the scene runtime, renderer modules and shader assets.
# Consumers of the static archive must also link and deploy the engine.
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
        INTERFACE_COMPILE_DEFINITIONS "$<$<PLATFORM_ID:Windows>:NOMINMAX>"
    )
endif()

option(CORONA_SDK_SHARED "Build the scene SDK as one shared library (runtime linked in)" OFF)

# C ABI implementation objects. They are linked into the shared scene SDK and
# into the tree-internal C bridge/tests; the static C++ SDK does not embed them.
add_library(corona_c_api_objects OBJECT
    c_api/ce_internal.cpp
    c_api/ce_types.cpp
    c_api/ce_engine.cpp
    c_api/ce_scene.cpp
    c_api/ce_actor.cpp
    c_api/ce_model.cpp
    c_api/ce_camera.cpp
    c_api/ce_audio.cpp
    c_api/ce_screenshot.cpp
    c_api/ce_material.cpp
    c_api/ce_trigger.cpp
)
target_include_directories(corona_c_api_objects PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_compile_features(corona_c_api_objects PRIVATE cxx_std_20)
target_link_libraries(corona_c_api_objects PRIVATE corona::vendor::ktm)
target_compile_definitions(corona_c_api_objects PRIVATE CE_API_BUILD)
set_target_properties(corona_c_api_objects PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

if(CORONA_SDK_SHARED)
    add_library(corona_sdk SHARED
        ${PROJECT_SOURCE_DIR}/include/CoronaEngine.h
        ${PROJECT_SOURCE_DIR}/include/CoronaEngineC.h
        types.cpp
        engine.cpp
        scene.cpp
        camera.cpp
        audio.cpp
        scene_state.h
        $<TARGET_OBJECTS:corona_c_api_objects>
    )
    # The shared SDK is a C ABI product: C++ symbols stay internal and only CE_API
    # functions are exported. The C++ sources still compile into the DLL.
    set_target_properties(corona_sdk PROPERTIES
        WINDOWS_EXPORT_ALL_SYMBOLS OFF
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON)
    # 场景专用装配：SDK 只启动场景系统，DLL 不依赖 CEF / Python。
    target_compile_definitions(corona_sdk PRIVATE CORONA_SDK_SCENE_RUNTIME=1)
    # C ABI 头对消费者切换到 dllimport；对象库本身用 CE_API_BUILD 导出。
    target_compile_definitions(corona_sdk PUBLIC CE_SHARED)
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

if(CORONA_SDK_SHARED)
    # Shared consumers are C hosts: ktm and C++20 are implementation details.
    target_link_libraries(corona_sdk
        PRIVATE corona::vendor::ktm
        PRIVATE CoronaEngine
    )
    target_compile_features(corona_sdk PRIVATE cxx_std_20)
else()
    target_link_libraries(corona_sdk
        PUBLIC corona::vendor::ktm
        PRIVATE CoronaEngine
    )
    target_compile_features(corona_sdk PUBLIC cxx_std_20)
endif()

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

if(NOT CORONA_SDK_SHARED)
    # Static C++ consumers need the public header's ktm dependency.
    install(DIRECTORY "${CORONA_THIRD_PARTY_DIR}/ktm/ktm"
            DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
            COMPONENT corona-sdk)
endif()

if(CORONA_SDK_SHARED)
    # Vision loads MODULEs by name. Build and install the registered plugins
    # even when package-sdk is the only target built in a clean directory.
    get_property(_sdk_plugins GLOBAL PROPERTY CORONA_VISION_PLUGIN_TARGETS)
    set(_sdk_runtime_dlls "$<TARGET_RUNTIME_DLLS:corona_sdk>")
    foreach(_plugin IN LISTS _sdk_plugins)
        add_dependencies(corona_sdk ${_plugin})
        install(FILES "$<TARGET_FILE:${_plugin}>"
                DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT corona-sdk)
        # A plugin may link private libraries such as the ReSTIR integrator.
        list(APPEND _sdk_runtime_dlls "$<TARGET_RUNTIME_DLLS:${_plugin}>")
    endforeach()

    # The native backend is part of corona-gpu-runtime. Slang loads modules
    # dynamically, so the link interface alone cannot describe the deployment.
    install(FILES "$<TARGET_FILE:corona-gpu-runtime>"
            DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT corona-sdk)
    install(DIRECTORY "${Horizon_BUILTIN_SLANG_DIR}/"
            DESTINATION ${CMAKE_INSTALL_BINDIR}/slang COMPONENT corona-sdk)
    if(WIN32)
        install(DIRECTORY "${Horizon_PACKAGE_RUNTIME_DIR}/"
                DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT corona-sdk
                FILES_MATCHING PATTERN "*.dll"
                PATTERN "slang-llvm.dll" EXCLUDE)
    endif()

    # Install the current link dependencies and the pinned FFmpeg binaries.
    install(FILES "$<REMOVE_DUPLICATES:${_sdk_runtime_dlls}>" ${CORONA_RESOURCE_FFMPEG_RUNTIME_DLLS}
            DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT corona-sdk)

    if(MSVC)
        install(FILES $<TARGET_PDB_FILE:corona_sdk>
                DESTINATION ${CMAKE_INSTALL_BINDIR}
                COMPONENT corona-sdk-symbols OPTIONAL)
    endif()
endif()
if(CORONA_SDK_SHARED)
    # The shared product promises only the C ABI; the C++ header is tree/static-only.
    install(FILES ${PROJECT_SOURCE_DIR}/include/CoronaEngineC.h
            DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
            COMPONENT corona-sdk)
else()
    install(FILES ${PROJECT_SOURCE_DIR}/include/CoronaEngine.h
                  ${PROJECT_SOURCE_DIR}/include/CoronaEngineC.h
            DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
            COMPONENT corona-sdk)
endif()
install(FILES ${PROJECT_SOURCE_DIR}/docs/c-abi-reference.md
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/doc/corona-sdk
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
