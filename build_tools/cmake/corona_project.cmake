# Top-level build rules, included from the repository-root CMakeLists.txt.
# Keep the root directory scope for targets, tests, and generated files.

set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# ------------------------------------------------------------------------------
# Modular Configuration Includes
# ------------------------------------------------------------------------------
include(corona_options)             # Global build options (editor/examples/runtime switches)

# Enable testing before adding dependency directories. Otherwise CMake can keep
# stale CTestTestfile.cmake files from a previously enabled dependency test suite.
include(CTest)
if(BUILD_CORONA_TESTING)
    enable_testing()
endif()

include(corona_plugins)
include(corona_editor)              # Consume the editor workspace prepared by bootstrap
corona_validate_editor_sources()
include(corona_python)              # Build-time Python interpreter
include(corona_nodejs)              # Install/check editor Node.js in the same Conda environment
include(corona_msvc_dependencies)   # Stable Ninja header tracking across console encodings
include(corona_compile_config)      # Compiler settings, standards, and shared definitions
include(corona_third_party)         # third-party submodule dependency targets
include(corona_ffmpeg)              # corona::ffmpeg + resource runtime DLL copying
include(corona_add_system)          # Helper for adding system modules
include(corona_add_host_program)    # Shared setup for example and consumer executables
include(corona_runtime_deps)        # Runtime dependency collection and copy helpers
option(CORONA_ENABLE_UI "Build native window support" ON)

# ------------------------------------------------------------------------------
# Subdirectories
# ------------------------------------------------------------------------------
add_subdirectory(src)               # Core engine libraries, Vision renderer and the host app

if(BUILD_CORONA_TESTING OR BUILD_TESTING)
    add_subdirectory(tests)         # Core engine module and integration tests
endif()

# Apply after all subdirectories have registered their tests, including tests
# contributed by dependency projects such as Horizon.
include(corona_test_runtime)
corona_configure_test_runtime("${CMAKE_CURRENT_SOURCE_DIR}")

# CPack configuration and package targets (editor ZIP/SFX, shared SDK ZIP).
# Included last so every install() rule and component is already registered.
include(corona_packaging)

# ------------------------------------------------------------------------------
# Configuration Summary
# ------------------------------------------------------------------------------
message(STATUS "")
message(STATUS "================================================================================")
message(STATUS "  CoronaEngine Configuration Summary")
message(STATUS "================================================================================")
message(STATUS "  Python executable     : ${Python_EXECUTABLE}")

if(Python_VERSION)
    message(STATUS "  Python version        : ${Python_VERSION}")
endif()

message(STATUS "  Build runtime         : ${BUILD_CORONA_RUNTIME}")
message(STATUS "  Build host app        : ${BUILD_CORONA_EXAMPLES}")
message(STATUS "  Build editor          : ${BUILD_CORONA_EDITOR}")
message(STATUS "  Auto install deps     : ${CORONA_AUTO_INSTALL_PY_DEPS}")
message(STATUS "================================================================================")
message(STATUS "")
