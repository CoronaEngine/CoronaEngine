# ==============================================================================
# corona_python.cmake
#
# Purpose:
# Provide Python discovery and dependency validation using the project virtual
# environment created by corona_venv.cmake.
#
# Overview:
# 1. Make sure .venv exists and its build requirements (Conan, Ninja) are installed.
# 2. Point CMake's FindPython at that environment. FindPython reports the venv
#    interpreter but takes headers, the import library and the shared runtime from
#    the base installation, which is what embedding needs.
# 3. Assert the interpreter is CPython 3.13.x to match the ABI (python313.lib) and
#    resolve the base prefix the packaged runtime is deployed from.
# 4. Validate requirements listed in `CoronaEngine/embedded_python/requirements.txt` via
#    `check_pip_modules.py`, optionally installing missing packages. Only runs
#    when `BUILD_CORONA_EDITOR` is enabled.
# 5. Create the `check_python_deps` custom target for manual re-validation.
#
# Design Goals:
# - Keep the build's Python tooling inside the checkout instead of a system or
#   Conda installation.
# - Provide clear error reporting during configuration.
# - Fail loudly rather than silently using the wrong interpreter.
# - Fail explicitly when dependencies are missing and auto-install is disabled.
# ==============================================================================

include_guard(GLOBAL)

if(NOT DEFINED CORONA_CONDA_ENV OR CORONA_CONDA_ENV STREQUAL "")
    # Retained only so an existing CMake cache does not fail on an unused variable.
    set(CORONA_CONDA_ENV "" CACHE STRING "Unused; the build uses .venv (see corona_venv.cmake)")
endif()

# ------------------------------------------------------------------------------
# Discover the project virtual environment
# ------------------------------------------------------------------------------
include(corona_venv)
corona_ensure_dev_venv("${PROJECT_SOURCE_DIR}" _corona_dev_python)
corona_venv_dir("${PROJECT_SOURCE_DIR}" _corona_venv)
corona_venv_python("${_corona_venv}" _corona_venv_python)
corona_venv_scripts_dir("${_corona_venv}" _corona_venv_scripts)

if(NOT EXISTS "${_corona_venv_python}")
    message(FATAL_ERROR
        "[Python] The project virtual environment is missing: ${_corona_venv_python}\n"
        "  Run 'python build_tools/dev.py configure' with a CPython ${CORONA_PYTHON_VERSION} "
        "interpreter, or delete .venv and re-run the CMake configure step.")
endif()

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

find_package(Python COMPONENTS Interpreter Development Development.Module REQUIRED)

# Verify the discovered interpreter really is the project environment's.
get_filename_component(_corona_py_real "${Python_EXECUTABLE}" REALPATH)
get_filename_component(_corona_venv_real "${_corona_venv_python}" REALPATH)

if(NOT _corona_py_real STREQUAL _corona_venv_real)
    message(FATAL_ERROR
        "[Python] 解释器不是项目虚拟环境的解释器，拒绝继续。\n"
        "  找到: ${Python_EXECUTABLE}\n"
        "  期望: ${_corona_venv_python}")
endif()

# Verify Python version is 3.13.x to match the ABI (python313.lib)
if(NOT Python_VERSION MATCHES "^3\\.13\\.")
    message(FATAL_ERROR
        "[Python] 需要 Python 3.13.x 以匹配 python313.lib ABI，实际为 ${Python_VERSION}\n"
        "  虚拟环境 ${_corona_venv} 的解释器版本不正确。\n"
        "  删除 .venv 后用 CPython 3.13 重新配置。")
endif()

# The virtual environment holds site-packages only: the standard library, the
# import library and the shared runtime live in the base installation it was
# created from. The packaged runtime must be deployed from there.
execute_process(
    COMMAND "${Python_EXECUTABLE}" -c "import sys; print(sys.base_prefix)"
    OUTPUT_VARIABLE Python_BASE_PREFIX
    RESULT_VARIABLE _corona_base_prefix_result
    ERROR_QUIET
    OUTPUT_STRIP_TRAILING_WHITESPACE
)
if(NOT _corona_base_prefix_result EQUAL 0 OR Python_BASE_PREFIX STREQUAL "")
    message(FATAL_ERROR
        "[Python] Could not resolve the base prefix of ${Python_EXECUTABLE}; "
        "the packaged runtime cannot be located without it.")
endif()

unset(_corona_py_real)
unset(_corona_venv_real)

message(STATUS "[Python] Final chosen interpreter: ${Python_EXECUTABLE} (${Python_VERSION})")

set(CORONA_PY_REQUIREMENTS_FILE "${CORONA_EMBEDDED_PYTHON_SOURCE_DIR}/requirements.txt")
set(CORONA_PY_CHECK_SCRIPT "${CORONA_BUILD_SCRIPTS_DIR}/check_pip_modules.py")

# ------------------------------------------------------------------------------
# Helper: run a Python script
# ------------------------------------------------------------------------------
function(corona_run_python OUT_RESULT)
    set(options)
    set(oneValueArgs SCRIPT WORKING_DIRECTORY)
    set(multiValueArgs ARGS)
    cmake_parse_arguments(CRP "${options}" "${oneValueArgs}" "${multiValueArgs}" ${ARGN})

    if(NOT CRP_SCRIPT)
        message(FATAL_ERROR "corona_run_python: SCRIPT is required")
    endif()

    if(NOT DEFINED Python_EXECUTABLE)
        message(FATAL_ERROR "corona_run_python: Python_EXECUTABLE is not defined")
    endif()

    if(NOT CRP_WORKING_DIRECTORY)
        set(CRP_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    endif()

    execute_process(
        COMMAND "${Python_EXECUTABLE}" "${CRP_SCRIPT}" ${CRP_ARGS}
        WORKING_DIRECTORY "${CRP_WORKING_DIRECTORY}"
        RESULT_VARIABLE _CRP_RES
        OUTPUT_VARIABLE _CRP_OUT
        ERROR_VARIABLE _CRP_ERR
    )
    set(${OUT_RESULT} ${_CRP_RES} PARENT_SCOPE)
    set(CORONA_LAST_PY_STDOUT "${_CRP_OUT}" PARENT_SCOPE)
    set(CORONA_LAST_PY_STDERR "${_CRP_ERR}" PARENT_SCOPE)
endfunction()

# ------------------------------------------------------------------------------
# Helper: validate Python requirements
# ------------------------------------------------------------------------------
function(corona_run_python_requirements_check)
    if(NOT EXISTS "${CORONA_PY_CHECK_SCRIPT}")
        message(FATAL_ERROR "[Python] Dependency check script missing: ${CORONA_PY_CHECK_SCRIPT}")
    endif()

    if(NOT EXISTS "${CORONA_PY_REQUIREMENTS_FILE}")
        message(FATAL_ERROR "[Python] requirements.txt not found: ${CORONA_PY_REQUIREMENTS_FILE}")
    endif()

    set(_CRP_ARGS -r "${CORONA_PY_REQUIREMENTS_FILE}" --no-unicode)

    if(CORONA_AUTO_INSTALL_PY_DEPS)
        list(APPEND _CRP_ARGS --auto-install)
    endif()

    message(STATUS "[Python] Running dependency check with interpreter: ${Python_EXECUTABLE}")
    corona_run_python(_CORONA_PY_RES
        SCRIPT "${CORONA_PY_CHECK_SCRIPT}"
        ARGS ${_CRP_ARGS}
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )

    if(NOT _CORONA_PY_RES EQUAL 0)
        if(CORONA_LAST_PY_STDOUT)
            message(STATUS "[Python] Checker stdout:\n${CORONA_LAST_PY_STDOUT}")
        endif()

        if(CORONA_LAST_PY_STDERR)
            message(STATUS "[Python] Checker stderr:\n${CORONA_LAST_PY_STDERR}")
        endif()

        message(FATAL_ERROR "[Python] Requirement check failed (exit code ${_CORONA_PY_RES}); see output above, fix issues, then re-run")
    else()
        message(STATUS "[Python] Requirements satisfied")
    endif()
endfunction()

if(BUILD_CORONA_EDITOR)
    corona_run_python_requirements_check()
    add_custom_target(check_python_deps
            COMMAND "${Python_EXECUTABLE}" "${CORONA_PY_CHECK_SCRIPT}" -r "${CORONA_PY_REQUIREMENTS_FILE}" --no-unicode
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            COMMENT "[Python] Manually trigger dependency check"
            VERBATIM
    )
endif()
