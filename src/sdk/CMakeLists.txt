# The scene SDK: public headers under include/corona/sdk, implementation here. The only
# public third-party dependency is ktm, the same math library the renderer uses.
add_library(corona_sdk STATIC
    types.cpp
    engine.cpp
    scene.cpp
    camera.cpp
    audio.cpp
    scene_state.h
)

add_library(corona::sdk ALIAS corona_sdk)

target_include_directories(corona_sdk PUBLIC
    ${PROJECT_SOURCE_DIR}/include
)

target_link_libraries(corona_sdk
    PUBLIC ktm::ktm
    # The runtime is the implementation detail the SDK wraps; consumers never see its headers.
    PRIVATE CoronaEngine
)

target_compile_features(corona_sdk PUBLIC cxx_std_20)

message(STATUS "[CoronaSDK] Scene SDK target configured")

# Packaging step one: the headers and the archive land in an install tree. A redistributable
# package is a separate decision: corona_sdk links the engine privately, so a consumer either
# gets the whole runtime alongside it or the SDK is rebuilt as a shared library with the runtime
# linked in. Until that is decided the config file is not generated.
include(GNUInstallDirs)
install(TARGETS corona_sdk ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY ${PROJECT_SOURCE_DIR}/include/corona/sdk
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/corona)