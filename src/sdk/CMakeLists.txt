# The scene SDK: the public C ABI header is include/CoronaEngineC.h; the C++ source SDK
# header is src/sdk/CoronaEngine.h (tree-internal, not installed). Implementation is here.
#
# The shared SDK ships the scene runtime, renderer modules and shader assets.
# Consumers of the static archive must also link and deploy the engine.
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# The tree-internal C++ SDK header includes <ktm/ktm.h>. Expose the vendored header-only
# library through a private imported target for the build; it is not installed or required
# by the public C ABI.
if(NOT TARGET corona::vendor::ktm)
    add_library(corona::vendor::ktm INTERFACE IMPORTED GLOBAL)
    set_target_properties(corona::vendor::ktm PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${CORONA_THIRD_PARTY_DIR}/ktm"
        INTERFACE_COMPILE_FEATURES "cxx_std_17"
        INTERFACE_COMPILE_DEFINITIONS "$<$<PLATFORM_ID:Windows>:NOMINMAX>"
    )
endif()

# C ABI implementation objects. They are linked into the shared scene SDK and
# into the tree-internal C bridge/tests; the static C++ SDK does not embed them.
add_library(corona_c_api_objects OBJECT
    c_api/internal.cpp
    c_api/engine.cpp
)
target_include_directories(corona_c_api_objects PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/src/sdk)
target_compile_features(corona_c_api_objects PRIVATE cxx_std_20)
target_link_libraries(corona_c_api_objects PRIVATE corona::vendor::ktm corona::reflection)
target_compile_definitions(corona_c_api_objects PRIVATE ABI_API_BUILD)
set_target_properties(corona_c_api_objects PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

if(CORONA_SDK_SHARED)
    add_library(corona_sdk SHARED
        ${PROJECT_SOURCE_DIR}/src/sdk/CoronaEngine.h
        ${PROJECT_SOURCE_DIR}/include/CoronaEngineC.h
        types.cpp
        engine.cpp
        scene.cpp
        camera.cpp
        audio.cpp
        scene_state.h
    )
    # The shared SDK is a C ABI product: C++ symbols stay internal and only ABI_API
    # functions are exported. The C++ sources still compile into the DLL.
    set_target_properties(corona_sdk PROPERTIES
        WINDOWS_EXPORT_ALL_SYMBOLS OFF
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON)
    # 场景专用装配：SDK 只启动场景系统，DLL 不依赖 CEF / Python。
    target_compile_definitions(corona_sdk PRIVATE CORONA_SDK_SCENE_RUNTIME=1)
    # C ABI 头对消费者切换到 dllimport；对象库本身用 ABI_API_BUILD 导出。
    target_compile_definitions(corona_sdk PUBLIC ABI_SHARED)
else()
    add_library(corona_sdk STATIC
        ${PROJECT_SOURCE_DIR}/src/sdk/CoronaEngine.h
        types.cpp
        engine.cpp
        scene.cpp
        camera.cpp
        audio.cpp
        scene_state.h
    )
endif()

target_link_libraries(corona_sdk PRIVATE corona_c_api_objects)
add_library(corona::sdk ALIAS corona_sdk)
set_target_properties(corona_sdk PROPERTIES EXPORT_NAME sdk)

# 完整宿主的静态 SDK：app（带 UI/Script/Network）与桥接层用它。与 CORONA_SDK_SHARED 无关，
# 始终以静态 + 完整运行时装配，避免把场景专用 DLL 塞给需要 UI 的宿主。
add_library(corona_sdk_full STATIC
    ${PROJECT_SOURCE_DIR}/src/sdk/CoronaEngine.h
    types.cpp
    engine.cpp
    scene.cpp
    camera.cpp
    audio.cpp
    scene_state.h
)
add_library(corona::sdk_full ALIAS corona_sdk_full)
if(CORONA_ENABLE_DIRECTL)
    target_compile_definitions(corona_sdk PRIVATE CORONA_ENABLE_DIRECTL=1)
    target_compile_definitions(corona_sdk_full PRIVATE CORONA_ENABLE_DIRECTL=1)
endif()
target_include_directories(corona_sdk_full PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/sdk>)
target_link_libraries(corona_sdk_full
    PUBLIC ktm::ktm
    PRIVATE CoronaEngine
)
target_compile_features(corona_sdk_full PUBLIC cxx_std_20)
add_subdirectory(reflection)


target_include_directories(corona_sdk PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/sdk>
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
    if(UNIX AND NOT APPLE)
        # Shared SDK lives in lib/ while its runtime dependencies live in bin/.
        set_property(TARGET corona_sdk PROPERTY INSTALL_RPATH "$ORIGIN/../bin")
    elseif(APPLE)
        set_property(TARGET corona_sdk PROPERTY INSTALL_RPATH "@loader_path/../bin")
    endif()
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

if(CORONA_SDK_SHARED)
    # Vision loads MODULEs by name. Build and install the registered plugins
    # even when package-sdk is the only target built in a clean directory.
    get_property(_sdk_plugins GLOBAL PROPERTY CORONA_VISION_PLUGIN_TARGETS)
    set(_sdk_runtime_dlls "$<TARGET_RUNTIME_DLLS:corona_sdk>")
    foreach(_plugin IN LISTS _sdk_plugins)
        add_dependencies(corona_sdk ${_plugin})
        if(APPLE)
            set_property(TARGET ${_plugin} PROPERTY INSTALL_RPATH "@loader_path")
        elseif(UNIX)
            set_property(TARGET ${_plugin} PROPERTY INSTALL_RPATH "$ORIGIN")
        endif()
        install(TARGETS ${_plugin}
                RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
                LIBRARY DESTINATION ${CMAKE_INSTALL_BINDIR}
                COMPONENT corona-sdk)
        # A plugin may link private libraries such as the ReSTIR integrator.
        list(APPEND _sdk_runtime_dlls "$<TARGET_RUNTIME_DLLS:${_plugin}>")
    endforeach()

    if(CORONA_ENABLE_DIRECTL)
        foreach(_file IN LISTS CORONA_DIRECTL_RUNTIME_FILES)
            get_filename_component(_dir "${_file}" DIRECTORY)
            install(FILES "$<TARGET_FILE_DIR:vision-integrator-directl>/directl/${_file}"
                    DESTINATION "${CMAKE_INSTALL_BINDIR}/directl/${_dir}" COMPONENT corona-sdk)
        endforeach()
    endif()

    # The native backend is part of corona-gpu-runtime. Slang loads modules
    # dynamically, so the link interface alone cannot describe the deployment.
    if(APPLE)
        set_property(TARGET corona-gpu-runtime PROPERTY INSTALL_RPATH "@loader_path")
    elseif(UNIX)
        set_property(TARGET corona-gpu-runtime PROPERTY INSTALL_RPATH "$ORIGIN")
    endif()
    install(TARGETS corona-gpu-runtime
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
            LIBRARY DESTINATION ${CMAKE_INSTALL_BINDIR}
            COMPONENT corona-sdk)
    install(DIRECTORY "${Horizon_BUILTIN_SLANG_DIR}/"
            DESTINATION ${CMAKE_INSTALL_BINDIR}/slang COMPONENT corona-sdk)
    if(WIN32)
        install(DIRECTORY "${Horizon_PACKAGE_RUNTIME_DIR}/"
                DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT corona-sdk
                FILES_MATCHING PATTERN "*.dll"
                PATTERN "slang-llvm.dll" EXCLUDE)
    endif()

    if(UNIX)
        # TARGET_RUNTIME_DLLS only enumerates Windows DLLs. Install the ELF or
        # Mach-O runtime closure explicitly so the SDK zip stays self-contained.
        foreach(_runtime_target IN ITEMS
                vision-base
                vision-integrator-ReSTIR)
            if(NOT TARGET ${_runtime_target})
                continue()
            endif()
            get_target_property(_runtime_type ${_runtime_target} TYPE)
            if(NOT _runtime_type STREQUAL "SHARED_LIBRARY"
               AND NOT _runtime_type STREQUAL "MODULE_LIBRARY")
                continue()
            endif()
            if(APPLE)
                set_property(TARGET ${_runtime_target} PROPERTY INSTALL_RPATH "@loader_path")
            else()
                set_property(TARGET ${_runtime_target} PROPERTY INSTALL_RPATH "$ORIGIN")
            endif()
            install(TARGETS ${_runtime_target}
                    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
                    LIBRARY DESTINATION ${CMAKE_INSTALL_BINDIR}
                    COMPONENT corona-sdk)
        endforeach()

        # Horizon/Slang are imported shared libraries. Their install RPATH is
        # prepared by horizon_package.py; placing them beside the plugins makes
        # every dependency relocatable via $ORIGIN or @loader_path.
        if(CORONA_HORIZON_PACKAGE_PREFIX)
            if(APPLE)
                file(GLOB _sdk_horizon_runtime LIST_DIRECTORIES false
                    "${CORONA_HORIZON_PACKAGE_PREFIX}/lib/*.dylib"
                    "${CORONA_HORIZON_PACKAGE_PREFIX}/lib/horizon/slang/lib/*.dylib")
            else()
                file(GLOB _sdk_horizon_runtime LIST_DIRECTORIES false
                    "${CORONA_HORIZON_PACKAGE_PREFIX}/lib/*.so*"
                    "${CORONA_HORIZON_PACKAGE_PREFIX}/lib/horizon/slang/lib/*.so*")
            endif()
            if(_sdk_horizon_runtime)
                install(FILES ${_sdk_horizon_runtime}
                        DESTINATION ${CMAKE_INSTALL_BINDIR}
                        COMPONENT corona-sdk)
            endif()
        endif()
        if(APPLE AND TARGET Vulkan::Loader)
            # Consumers link @rpath/libvulkan.1.dylib; ship the in-tree loader
            # under that install name beside the other SDK runtime libraries.
            install(FILES "$<TARGET_FILE:Vulkan::Loader>"
                    DESTINATION ${CMAKE_INSTALL_BINDIR}
                    RENAME "libvulkan.1.dylib"
                    COMPONENT corona-sdk)
        endif()
    endif()

    # Install the current link dependencies and the pinned FFmpeg binaries.
    if(WIN32)
        install(FILES "$<REMOVE_DUPLICATES:${_sdk_runtime_dlls}>" ${CORONA_RESOURCE_FFMPEG_RUNTIME_DLLS}
                DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT corona-sdk)
    endif()

    if(MSVC)
        install(FILES $<TARGET_PDB_FILE:corona_sdk>
                DESTINATION ${CMAKE_INSTALL_BINDIR}
                COMPONENT corona-sdk-symbols OPTIONAL)
    endif()
endif()
# The installed include surface is the C ABI only. The C++ SDK header remains
# tree-internal at src/sdk/CoronaEngine.h.
install(FILES ${PROJECT_SOURCE_DIR}/include/CoronaEngineC.h
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        COMPONENT corona-sdk)
# Derive the packaged reference from the same declarations as the SDK.
set(_abi_header "${PROJECT_SOURCE_DIR}/include/CoronaEngineC.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_abi_header}")
file(READ "${_abi_header}" _abi_source)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/c-abi-reference.md"
     CONTENT "# CoronaEngine C ABI\n\n```c\n${_abi_source}\n```\n")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/c-abi-reference.md"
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
