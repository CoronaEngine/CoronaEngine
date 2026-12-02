# The scene SDK: public headers under include/corona/sdk, implementation here. The only public
# third-party dependency is ktm.
#
# Packaging status (interim, "ship the engine's runtime alongside"):
#   corona_sdk is a STATIC library that links the engine privately. A static archive cannot carry
#   those objects to a consumer, so the installed package only provides the SDK archive, the
#   headers and a config that points at both. A consumer must also link the engine's libraries
#   and ship the runtime DLLs (Vision/Ocarina/Horizon/FFmpeg/Slang). Making the SDK self-contained
#   needs the engine's services to become instance-scoped first.
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(CORONA_SDK_SHARED "Build the scene SDK as one shared library (runtime linked in)" OFF)

if(CORONA_SDK_SHARED)
    add_library(corona_sdk SHARED
        types.cpp
        engine.cpp
        scene.cpp
        camera.cpp
        audio.cpp
        scene_state.h
    )
    set_target_properties(corona_sdk PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
else()
    add_library(corona_sdk STATIC
        types.cpp
        engine.cpp
        scene.cpp
        camera.cpp
        audio.cpp
        scene_state.h
    )
endif()

add_library(corona::sdk ALIAS corona_sdk)

target_include_directories(corona_sdk PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_link_libraries(corona_sdk
    PUBLIC ktm::ktm
    PRIVATE CoronaEngine
)

target_compile_features(corona_sdk PUBLIC cxx_std_20)

install(TARGETS corona_sdk
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        COMPONENT corona-sdk)
if(CORONA_SDK_SHARED)
    # 调试符号随包发布，消费方崩溃时能解析到源码行。
    install(FILES $<TARGET_PDB_FILE:corona_sdk>
            DESTINATION ${CMAKE_INSTALL_BINDIR}
            COMPONENT corona-sdk OPTIONAL)
endif()
install(DIRECTORY ${PROJECT_SOURCE_DIR}/include/corona/sdk
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/corona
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
        ${PROJECT_SOURCE_DIR}/include/corona/sdk/README.md
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/corona-sdk
        COMPONENT corona-sdk)

message(STATUS "[CoronaSDK] Scene SDK target configured")