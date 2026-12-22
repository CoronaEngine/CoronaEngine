# ==============================================================================
# corona_packaging.cmake
#
# CPack configuration and package targets. This replaces the Python release
# packager: install rules (components) decide what goes into a package, CPack
# builds the ZIP, and the SFX target invokes 7-Zip through a CMake script for
# the self-extracting installer.
#
#   package-editor      -> dist/CoronaEngine-Editor-<version>-win64.zip
#   package-editor-sfx  -> dist/CoronaEngine-Editor-<version>-win64-Setup.exe
#   package-player      -> dist/CoronaEngine-Player-<version>-win64.zip
#   package-sdk         -> dist/corona-sdk-<version>-win64.zip   (shared SDK only)
#
# The package targets depend on the artifacts they need, so a plain
# `cmake --build <dir> --target package-editor` also builds the host.
# ==============================================================================

include_guard(GLOBAL)

set(CORONA_SEVEN_ZIP_DIR "C:/Program Files/7-Zip" CACHE PATH
    "7-Zip installation used by the editor SFX package target (7z.exe and 7z.sfx)")

set(CPACK_GENERATOR "ZIP")
set(CPACK_PACKAGE_NAME "CoronaEngine")
set(CPACK_PACKAGE_VENDOR "CoronaEngine")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Corona Engine runtime, editor payload and SDK")
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}/dist")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "CoronaEngine")
set(CPACK_PACKAGE_FILE_NAME "CoronaEngine-Editor-${PROJECT_VERSION}-win64")
set(CPACK_COMPONENTS_ALL "corona-editor")
# The editor package has always unpacked its files at the archive root.
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY OFF)
set(CPACK_VERBATIM_VARIABLES ON)
include(CPack)

# CPackConfig-<package>.cmake files include the generated CPackConfig.cmake and
# then override the per-package settings. This gives every target its own file
# name, component set and top-level layout while sharing the base configuration.
set(_corona_cpack_base "${CMAKE_BINARY_DIR}/CPackConfig.cmake")

if(TARGET corona_engine)
    set(_corona_cpack_editor "${CMAKE_BINARY_DIR}/CPackConfig-editor.cmake")
    file(WRITE "${_corona_cpack_editor}"
        "include(\"${_corona_cpack_base}\")\n"
        "set(CPACK_GENERATOR \"ZIP\")\n"
        "set(CPACK_COMPONENTS_ALL \"corona-editor\")\n"
        "set(CPACK_INSTALL_CMAKE_PROJECTS \"${CMAKE_BINARY_DIR};CoronaEngine;corona-editor;/\")\n"
        "set(CPACK_PACKAGE_FILE_NAME \"CoronaEngine-Editor-${PROJECT_VERSION}-win64\")\n"
        "set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY OFF)\n"
        "set(CPACK_PACKAGE_DIRECTORY \"${CMAKE_BINARY_DIR}/dist\")\n")

    add_custom_target(package-editor
        COMMAND "${CMAKE_CPACK_COMMAND}" --config "${_corona_cpack_editor}" -C "$<CONFIG>"
        DEPENDS corona_engine
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        USES_TERMINAL
        VERBATIM
        COMMENT "Packaging CoronaEngine editor ZIP with CPack")

    add_custom_target(package-editor-sfx
        COMMAND "${CMAKE_COMMAND}"
            "-DCORONA_SFX_BUILD_DIR=${CMAKE_BINARY_DIR}"
            "-DCORONA_SFX_CONFIG=$<CONFIG>"
            "-DCORONA_SFX_VERSION=${PROJECT_VERSION}"
            "-DCORONA_SFX_OUT_DIR=${CMAKE_BINARY_DIR}/dist"
            "-DCORONA_SFX_SEVEN_ZIP_DIR=${CORONA_SEVEN_ZIP_DIR}"
            "-DCORONA_SFX_TEMPLATE_DIR=${CORONA_BUILD_TOOLS_DIR}/packaging/editor"
            -P "${CORONA_BUILD_TOOLS_DIR}/cmake/corona_editor_sfx.cmake"
        DEPENDS corona_engine
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        USES_TERMINAL
        VERBATIM
        COMMENT "Building the CoronaEngine editor 7-Zip SFX installer")

    if(CORONA_EDITOR_PACKAGE_PYTHON_BRIDGE AND NOT CORONA_EDITOR_PYTHON_BRIDGE_FILE
            AND TARGET corona_python_bridge AND NOT CORONA_SDK_SHARED)
        add_dependencies(package-editor corona_python_bridge)
        add_dependencies(package-editor-sfx corona_python_bridge)
    endif()

    set(_corona_cpack_player "${CMAKE_BINARY_DIR}/CPackConfig-player.cmake")
    file(WRITE "${_corona_cpack_player}"
        "include(\"${_corona_cpack_base}\")\n"
        "set(CPACK_GENERATOR \"ZIP\")\n"
        "set(CPACK_COMPONENTS_ALL \"corona-player\")\n"
        "set(CPACK_INSTALL_CMAKE_PROJECTS \"${CMAKE_BINARY_DIR};CoronaEngine;corona-player;/\")\n"
        "set(CPACK_PACKAGE_FILE_NAME \"CoronaEngine-Player-${PROJECT_VERSION}-win64\")\n"
        "set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY OFF)\n"
        "set(CPACK_PACKAGE_DIRECTORY \"${CMAKE_BINARY_DIR}/dist\")\n")

    add_custom_target(package-player
        COMMAND "${CMAKE_CPACK_COMMAND}" --config "${_corona_cpack_player}" -C "$<CONFIG>"
        DEPENDS corona_engine
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        USES_TERMINAL
        VERBATIM
        COMMENT "Packaging the CoronaEngine Player Runtime ZIP with CPack")
else()
    # A previous configure may have produced these wrappers; drop them so a
    # stale config file cannot package a component that no longer exists.
    file(REMOVE "${CMAKE_BINARY_DIR}/CPackConfig-editor.cmake")
    file(REMOVE "${CMAKE_BINARY_DIR}/CPackConfig-player.cmake")
endif()

if(CORONA_SDK_SHARED AND TARGET corona_sdk)
    set(_corona_cpack_sdk "${CMAKE_BINARY_DIR}/CPackConfig-sdk.cmake")
    file(WRITE "${_corona_cpack_sdk}"
        "include(\"${_corona_cpack_base}\")\n"
        "set(CPACK_GENERATOR \"ZIP\")\n"
        "set(CPACK_COMPONENTS_ALL \"corona-sdk\")\n"
        "set(CPACK_INSTALL_CMAKE_PROJECTS \"${CMAKE_BINARY_DIR};CoronaEngine;corona-sdk;/\")\n"
        "set(CPACK_PACKAGE_FILE_NAME \"corona-sdk-${PROJECT_VERSION}-win64\")\n"
        "set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY ON)\n"
        "set(CPACK_PACKAGE_DIRECTORY \"${CMAKE_BINARY_DIR}/dist\")\n")

    add_custom_target(package-sdk
        COMMAND "${CMAKE_CPACK_COMMAND}" --config "${_corona_cpack_sdk}" -C "$<CONFIG>"
        DEPENDS corona_sdk
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        USES_TERMINAL
        VERBATIM
        COMMENT "Packaging the self-contained Corona scene SDK with CPack")
else()
    file(REMOVE "${CMAKE_BINARY_DIR}/CPackConfig-sdk.cmake")
endif()
