# ==============================================================================
# corona_venv.cmake
#
# Purpose:
#   Own the Python environment the build runs in.
#
# Why a plain virtual environment instead of Conda:
#   The build installs its tools, including Conan and Ninja, from PyPI. Conda is a second, large
#   package manager that had to be located and driven differently on every
#   platform; locating it was the first thing that failed on a fresh Linux/macOS
#   machine. A venv is created by the same interpreter the engine must link
#   against, needs no package manager, and keeps the tooling inside the checkout.
#
#   Git is deliberately *not* provisioned here: it is a system prerequisite and
#   is documented as such in the README.
#
# Layout created by this module (all git-ignored):
#   .venv/bin|Scripts/python   interpreter that runs dev.py and Conan
#   .venv/bin|Scripts/conan    from build_tools/requirements-build.txt
#   .venv/bin|Scripts/ninja    from build_tools/requirements-build.txt
#
# The engine links the development library for the selected CPython interpreter.
# ==============================================================================

include_guard(GLOBAL)

set(CORONA_PYTHON_MIN_VERSION "3.10")
set(CORONA_BUILD_REQUIREMENTS "${CORONA_BUILD_TOOLS_DIR}/requirements-build.txt")

# corona_venv_dir(<repo_root> <out_var>) - where the environment lives.
# Defaults to <repo>/.venv; CORONA_VENV lets a caller keep it elsewhere (a checkout
# on a path that disallows executable content, or a shared CI environment).
# build_tools/cmake/corona_local.cmake sets it for one machine without touching the
# environment; see that file's example for when that is necessary.
function(corona_venv_dir REPO_ROOT OUT_VAR)
    if(DEFINED CORONA_VENV AND NOT "${CORONA_VENV}" STREQUAL "")
        get_filename_component(_venv_dir "${CORONA_VENV}" ABSOLUTE BASE_DIR "${REPO_ROOT}")
    else()
        set(_venv_dir "${REPO_ROOT}/.venv")
    endif()
    set(${OUT_VAR} "${_venv_dir}" PARENT_SCOPE)
endfunction()

# corona_venv_python(<venv_dir> <out_var>) - interpreter path inside a venv.
function(corona_venv_python VENV_DIR OUT_VAR)
    if(WIN32)
        set(${OUT_VAR} "${VENV_DIR}/Scripts/python.exe" PARENT_SCOPE)
    else()
        set(${OUT_VAR} "${VENV_DIR}/bin/python" PARENT_SCOPE)
    endif()
endfunction()

# corona_venv_scripts_dir(<venv_dir> <out_var>) - where pip puts conan and ninja.
function(corona_venv_scripts_dir VENV_DIR OUT_VAR)
    if(WIN32)
        set(${OUT_VAR} "${VENV_DIR}/Scripts" PARENT_SCOPE)
    else()
        set(${OUT_VAR} "${VENV_DIR}/bin" PARENT_SCOPE)
    endif()
endfunction()

# corona_probe_python(<exe> <out_version> <out_ok>)
# Reports "major.minor" and whether it is the CPython the engine links against.
function(corona_probe_python PYTHON OUT_VERSION OUT_OK)
    set(${OUT_VERSION} "" PARENT_SCOPE)
    set(${OUT_OK} FALSE PARENT_SCOPE)

    if(NOT EXISTS "${PYTHON}")
        return()
    endif()

    # TIMEOUT matters: the Microsoft Store "python3" alias is a stub that pops a
    # dialog instead of running, and configure must not hang on it.
    execute_process(
        COMMAND "${PYTHON}" -c
                "import sys, sysconfig; print('%d.%d' % sys.version_info[:2]); sys.exit(sys.implementation.name != 'cpython' or bool(sysconfig.get_config_var('Py_GIL_DISABLED')))"
        OUTPUT_VARIABLE _version
        RESULT_VARIABLE _result
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE
        TIMEOUT 20
    )
    if(NOT _result EQUAL 0)
        return()
    endif()

    set(${OUT_VERSION} "${_version}" PARENT_SCOPE)
    if(_version VERSION_GREATER_EQUAL CORONA_PYTHON_MIN_VERSION AND _version VERSION_LESS 4)
        set(${OUT_OK} TRUE PARENT_SCOPE)
    endif()
endfunction()

# corona_python_launcher(<out_var>)
# Resolves the Windows "py" launcher to the interpreter it selects, so the launcher
# itself never has to be threaded through every command line.
function(corona_python_launcher OUT_VAR)
    set(${OUT_VAR} "" PARENT_SCOPE)
    if(NOT WIN32)
        return()
    endif()
    find_program(_corona_py_launcher NAMES py NO_CACHE)
    if(NOT _corona_py_launcher)
        return()
    endif()
    execute_process(
        COMMAND "${_corona_py_launcher}" -3
                -c "import sys; print(sys.executable)"
        OUTPUT_VARIABLE _resolved
        RESULT_VARIABLE _result
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE
        TIMEOUT 20
    )
    if(_result EQUAL 0 AND EXISTS "${_resolved}")
        set(${OUT_VAR} "${_resolved}" PARENT_SCOPE)
    endif()
endfunction()

# corona_find_base_python(<out_var> <out_version>)
# Finds the interpreter a new virtual environment is created from.
function(corona_find_base_python OUT_VAR OUT_VERSION)
    if(DEFINED CORONA_PYTHON AND NOT "${CORONA_PYTHON}" STREQUAL "")
        set(_candidates "${CORONA_PYTHON}")
    else()
        corona_python_launcher(_launcher_python)
        set(_candidates "${_launcher_python}" python3 python)
        list(REMOVE_ITEM _candidates "")
    endif()

    set(_tried)
    foreach(_candidate IN LISTS _candidates)
        set(_executable "")
        if(IS_ABSOLUTE "${_candidate}")
            if(EXISTS "${_candidate}")
                set(_executable "${_candidate}")
            endif()
        else()
            unset(_found_python)
            find_program(_found_python NAMES "${_candidate}" NO_CACHE)
            if(_found_python)
                set(_executable "${_found_python}")
            endif()
        endif()
        if(_executable STREQUAL "")
            continue()
        endif()

        corona_probe_python("${_executable}" _version _ok)
        list(APPEND _tried "${_executable} (${_version})")
        if(_ok)
            set(${OUT_VAR} "${_executable}" PARENT_SCOPE)
            set(${OUT_VERSION} "${_version}" PARENT_SCOPE)
            return()
        endif()
    endforeach()

    if(CORONA_PYTHON)
        message(FATAL_ERROR
            "CORONA_PYTHON='${CORONA_PYTHON}' must select a GIL-enabled CPython 3 interpreter "
            "(minimum ${CORONA_PYTHON_MIN_VERSION}).")
    endif()

    # Also accept installations that expose only a versioned python3.x name.
    set(Python3_FIND_IMPLEMENTATIONS CPython)
    set(Python3_FIND_ABI ANY ANY ANY OFF)
    find_package(Python3 ${CORONA_PYTHON_MIN_VERSION}...<4 QUIET COMPONENTS Interpreter)
    if(Python3_FOUND)
        set(${OUT_VAR} "${Python3_EXECUTABLE}" PARENT_SCOPE)
        set(${OUT_VERSION} "${Python3_VERSION_MAJOR}.${Python3_VERSION_MINOR}" PARENT_SCOPE)
        return()
    endif()

    # Nothing usable on the host. Rather than stopping the configure with an
    # instruction to install Python, provision the pinned distribution the module
    # below ships for exactly this case, so a fresh checkout builds as-is.
    get_filename_component(_corona_repo_root "${CORONA_BUILD_TOOLS_DIR}" DIRECTORY)
    # CMAKE_CURRENT_FUNCTION_LIST_DIR, not CMAKE_CURRENT_LIST_DIR: this function is
    # also called from other files (and from cmake -P scripts), where the latter
    # would point at the caller and the include would fail.
    include("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/corona_python_managed.cmake")
    corona_ensure_managed_python("${_corona_repo_root}" _managed_python)
    if(NOT "${_managed_python}" STREQUAL "")
        corona_probe_python("${_managed_python}" _managed_version _managed_ok)
        string(REGEX MATCH "^[0-9]+[.][0-9]+" _managed_minor "${CORONA_MANAGED_PYTHON_VERSION}")
        if(_managed_ok AND _managed_version VERSION_EQUAL _managed_minor)
            message(STATUS
                "[Python] Using the provisioned interpreter ${_managed_python} (${_managed_version})")
            set(${OUT_VAR} "${_managed_python}" PARENT_SCOPE)
            set(${OUT_VERSION} "${_managed_version}" PARENT_SCOPE)
            return()
        endif()
        message(WARNING
            "[Python] The provisioned interpreter ${_managed_python} reports "
            "'${_managed_version}'; expected GIL-enabled CPython ${_managed_minor}.")
    endif()

    message(FATAL_ERROR
        "No supported CPython 3 interpreter was found (minimum ${CORONA_PYTHON_MIN_VERSION}).\n"
        "  Candidates tried: ${_tried}\n"
        "  Set -DCORONA_PYTHON=<path to the interpreter>, put it on PATH, or place the "
        "pinned distribution under CORONA_MANAGED_PYTHON_DIR.")
endfunction()

# corona_ensure_dev_venv(<repo_root> <out_python>)
# Creates .venv when missing and keeps build_tools/requirements-build.txt installed.
function(corona_ensure_dev_venv REPO_ROOT OUT_PYTHON)
    corona_venv_dir("${REPO_ROOT}" _venv)
    corona_venv_python("${_venv}" _venv_python)

    if(CORONA_PYTHON OR NOT EXISTS "${_venv}/pyvenv.cfg")
        corona_find_base_python(_base_python _base_version)
    endif()
    if(NOT EXISTS "${_venv}/pyvenv.cfg")
        message(STATUS "[Python] Creating virtual environment at ${_venv}")
        execute_process(
            COMMAND "${_base_python}" -m venv --clear "${_venv}"
            RESULT_VARIABLE _create_result
            ERROR_VARIABLE _create_error
        )
        if(NOT _create_result EQUAL 0)
            message(FATAL_ERROR
                "[Python] Failed to create ${_venv} (exit ${_create_result}):\n${_create_error}")
        endif()
    endif()

    corona_probe_python("${_venv_python}" _version _ok)
    if(NOT _ok)
        message(FATAL_ERROR
            "[Python] ${_venv_python} must be CPython 3, version ${CORONA_PYTHON_MIN_VERSION} or newer.")
    elseif(CORONA_PYTHON AND NOT _version VERSION_EQUAL _base_version)
        message(FATAL_ERROR
            "[Python] ${_venv} uses ${_version}, but CORONA_PYTHON selects ${_base_version}. "
            "Set CORONA_VENV to a separate directory for the selected version.")
    endif()

    if(NOT EXISTS "${CORONA_BUILD_REQUIREMENTS}")
        message(FATAL_ERROR "[Python] Missing requirement list: ${CORONA_BUILD_REQUIREMENTS}")
    endif()

    # Decide whether pip is needed at all by comparing the installed versions with
    # the exact pins in the requirement list. Calling pip unconditionally would ask
    # the index to resolve the list on every configure, which turned a single fresh
    # configure into a 15-minute wait on a slow network - and an offline configure
    # into a failure for no reason.
    file(STRINGS "${CORONA_BUILD_REQUIREMENTS}" _requirement_lines
        REGEX "^[A-Za-z0-9_.-]+[<>=!~]")
    set(_pins)
    set(_pin_names)
    set(_all_pinned TRUE)
    foreach(_line IN LISTS _requirement_lines)
        # file(STRINGS) keeps the CR of a CRLF file; matching without stripping it
        # made every pin look unpinned and forced a pip run on every configure.
        string(STRIP "${_line}" _line)
        # Explicit character set: CMake's regex cannot express a negated bracket
        # containing a POSIX class (`[^[:space:]]` never matches here).
        if(_line MATCHES "^([A-Za-z0-9_.-]+)==([A-Za-z0-9_.+-]+)$")
            list(APPEND _pins "${CMAKE_MATCH_1}==${CMAKE_MATCH_2}")
            list(APPEND _pin_names "${CMAKE_MATCH_1}")
        else()
            set(_all_pinned FALSE)
        endif()
    endforeach()

    set(_need_install TRUE)
    if(_all_pinned AND _pin_names)
        set(_probe "import importlib.metadata as m, sys; print('|'.join(n + '==' + m.version(n) for n in sys.argv[1:]))")
        execute_process(
            COMMAND "${_venv_python}" -c "${_probe}" ${_pin_names}
            OUTPUT_VARIABLE _installed_versions
            RESULT_VARIABLE _probe_result
            ERROR_QUIET
            OUTPUT_STRIP_TRAILING_WHITESPACE
        )
        string(JOIN "|" _expected_versions ${_pins})
        if(_probe_result EQUAL 0 AND "${_installed_versions}" STREQUAL "${_expected_versions}")
            set(_need_install FALSE)
        endif()
    endif()

    if(_need_install)
        message(STATUS "[Python] Installing build requirements into ${_venv}")
        # No --quiet: this is the first network access of a fresh checkout, and a
        # silent multi-minute resolve is indistinguishable from a hang.
        #
        # --timeout/--retries are deliberate. On a host with IPv6 enabled but not
        # routable, every index request first waits for the OS connect timeout of the
        # AAAA address before falling back to IPv4. pip's defaults turned a two-wheel
        # install into a 15-minute wait here; a short timeout fails that attempt fast
        # and the IPv4 retry succeeds immediately.
        execute_process(
            COMMAND "${_venv_python}" -m pip install
                    --disable-pip-version-check --no-input --upgrade
                    --timeout 15 --retries 2
                    -r "${CORONA_BUILD_REQUIREMENTS}"
            RESULT_VARIABLE _pip_result
            OUTPUT_VARIABLE _pip_output
            ERROR_VARIABLE _pip_error
        )
        if(NOT _pip_result EQUAL 0)
            message(FATAL_ERROR
                "[Python] pip install failed (exit ${_pip_result}).\n"
                "  Requirements: ${CORONA_BUILD_REQUIREMENTS}\n"
                "  ${_pip_output}\n${_pip_error}")
        endif()
        message(STATUS "[Python] ${_pip_output}")
    endif()

    set(${OUT_PYTHON} "${_venv_python}" PARENT_SCOPE)
endfunction()
