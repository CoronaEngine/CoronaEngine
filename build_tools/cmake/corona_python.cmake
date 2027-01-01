# The build only needs the project interpreter. Embedding belongs to the plugin.
include_guard(GLOBAL)

if(NOT DEFINED CORONA_CONDA_ENV OR CORONA_CONDA_ENV STREQUAL "")
    # Retained only so an existing CMake cache does not fail on an unused variable.
    set(CORONA_CONDA_ENV "" CACHE STRING "Unused; the build uses .venv (see corona_venv.cmake)")
endif()

# ------------------------------------------------------------------------------
# Discover the project virtual environment
# ------------------------------------------------------------------------------
include(corona_venv)
corona_ensure_dev_venv("${PROJECT_SOURCE_DIR}" Python_EXECUTABLE)
corona_venv_dir("${PROJECT_SOURCE_DIR}" _corona_venv)

message(STATUS "[Python] Using virtual environment: ${_corona_venv}")

# ------------------------------------------------------------------------------
# Python Discovery
# ------------------------------------------------------------------------------
set(Python3_ROOT_DIR "${_corona_venv}" CACHE FILEPATH "Project virtual environment" FORCE)
set(Python_ROOT_DIR "${_corona_venv}" CACHE FILEPATH "Project virtual environment" FORCE)

# Narrow the search to the project environment. FindPython reports the interpreter
# from the venv but takes the headers, the import library and the shared runtime
# from the base installation it was created from, which is exactly what linking
# against python3XX needs.
set(Python_FIND_STRATEGY   LOCATION)   # honour ROOT_DIR location
set(Python_FIND_REGISTRY   NEVER)      # ignore Python installs registered in the Windows registry
set(Python_FIND_VIRTUALENV STANDARD)   # resolve base prefix for the Development component

if(NOT "python" IN_LIST CORONA_PLUGIN_NAMES)
    set(CORONA_ENABLE_PYTHON OFF)
endif()
find_package(Python ${CORONA_PYTHON_MIN_VERSION}...<4 COMPONENTS Interpreter REQUIRED)

message(STATUS "[Python] Final chosen interpreter: ${Python_EXECUTABLE} (${Python_VERSION})")
