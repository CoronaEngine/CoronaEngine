# Public CMake entry point. Build implementation lives in build_tools/.
cmake_minimum_required(VERSION 4.0)

include("${CMAKE_CURRENT_LIST_DIR}/build_tools/cmake/corona_paths.cmake")
list(APPEND CMAKE_MODULE_PATH
    "${CORONA_BUILD_TOOLS_DIR}/cmake"
)

# Optional machine-local toolchain locations (git-ignored, see
# build_tools/cmake/corona_local.cmake.example). Absent on a clean checkout.
include(corona_local OPTIONAL)

include(corona_dev_bootstrap)
corona_dev_bootstrap()

# Keep project() here so toolchain setup precedes compiler detection.
project(CoronaEngine
    VERSION 0.5.0
    HOMEPAGE_URL "https://github.com/CoronaEngine/CoronaEngine"
    LANGUAGES C CXX
)

if(APPLE)
    # Engine/Horizon presentation adapters use Objective-C++, and GLFW's Cocoa
    # backend uses Objective-C. Both languages are needed by the same build.
    enable_language(OBJC)
    enable_language(OBJCXX)
endif()

include(corona_project)
