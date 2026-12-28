# ==============================================================================
# corona_options.cmake
#
# Purpose:
# Centralize project-level options and high-level feature toggles.
#
# Notes:
# - Consolidates boolean/path/version switches that may be provided via `-D`.
# - Provides a single place to document and extend build configuration knobs.
# - Future feature switches (tests, installers, additional third parties) should
# also be added here.
# ==============================================================================

include_guard(GLOBAL)

if(POLICY CMP0077)
    cmake_policy(SET CMP0077 NEW)
endif()

option(CORONA_AUTO_INSTALL_PY_DEPS "Auto-install missing Python packages during configure" ON)
option(BUILD_SHARED_LIBS "Build as shared libraries (default OFF for static)" OFF)
option(BUILD_CORONA_EDITOR "Build Corona editor" ON)
option(CORONA_ENABLE_PYTHON "Build the embedded Python host module" ON)
option(BUILD_CORONA_RUNTIME "Build Corona runtime" ON)
option(CORONA_SDK_SHARED "Build the scene SDK as one self-contained shared library" OFF)
option(BUILD_CORONA_TESTING "Build Corona test suite" ${PROJECT_IS_TOP_LEVEL})
option(BUILD_CORONA_EXAMPLES "Build the CoronaEngine host application (historical option name)" ${PROJECT_IS_TOP_LEVEL})
option(CORONA_BUILD_HARDWARE "Build Corona Hardware features" ON)
option(CORONA_EDITOR_PACKAGE_KEEP_ALL_LOCALES "Keep all CEF locales in the editor package" OFF)
option(CORONA_EDITOR_PACKAGE_PYTHON_BRIDGE "Include corona_python_bridge.dll in the editor package when one is found" ON)

# ------------------------------------------------------------------------------
# Vision is a required part of every engine build.
# Vulkan and Slang requirements are validated by the Ocarina target.
# ------------------------------------------------------------------------------
option(CORONA_ENABLE_FSR31 "Use FSR 3.1 upscaling and frame generation for real-time Vision rendering" OFF)
# Additional tests remain optional.
option(VISION_BUILD_TESTS   "Build Vision test executables"                       OFF)
option(VISION_UNITY_BUILD   "Enable unity build for Vision plugin sources"        OFF)
option(VISION_INTERACTIVE_AUX_WORK "Enable optional non-render work in Vision interactive mode" ON)
message(STATUS "[Options] CORONA_AUTO_INSTALL_PY_DEPS             = ${CORONA_AUTO_INSTALL_PY_DEPS}")
message(STATUS "[Options] BUILD_SHARED_LIBS                       = ${BUILD_SHARED_LIBS}")
message(STATUS "[Options] BUILD_CORONA_EDITOR                     = ${BUILD_CORONA_EDITOR}")
message(STATUS "[Options] CORONA_ENABLE_PYTHON                    = ${CORONA_ENABLE_PYTHON}")
message(STATUS "[Options] BUILD_CORONA_RUNTIME                    = ${BUILD_CORONA_RUNTIME}")
message(STATUS "[Options] BUILD_CORONA_TESTING                    = ${BUILD_CORONA_TESTING}")
message(STATUS "[Options] BUILD_CORONA_EXAMPLES                   = ${BUILD_CORONA_EXAMPLES}")
message(STATUS "[Options] CORONA_BUILD_HARDWARE                   = ${CORONA_BUILD_HARDWARE}")
message(STATUS "[Options] CORONA_EDITOR_PACKAGE_KEEP_ALL_LOCALES  = ${CORONA_EDITOR_PACKAGE_KEEP_ALL_LOCALES}")
message(STATUS "[Options] CORONA_EDITOR_PACKAGE_PYTHON_BRIDGE    = ${CORONA_EDITOR_PACKAGE_PYTHON_BRIDGE}")
message(STATUS "[Options] CORONA_ENABLE_FSR31                     = ${CORONA_ENABLE_FSR31}")
message(STATUS "[Options] VISION_BUILD_TESTS                      = ${VISION_BUILD_TESTS}")
