# ==============================================================================
# corona_python_managed.cmake
#
# Purpose:
#   Provide the CPython 3.13 the build needs when the host does not already have
#   one, so a fresh checkout never starts with "install Python 3.13 first".
#
# Why this exists:
#   3.13 is an ABI requirement, not a preference: the engine links libpython
#   through nanobind (src/systems/script, src/systems/ui) and the editor deploys
#   the interpreter runtime. Asking every machine to install that version first
#   makes the first build depend on a manual step that fails differently on each
#   OS, which is exactly the problem the Node.js provisioning already solved for
#   the editor frontend.
#
# What is downloaded:
#   python-build-standalone's `install_only` distribution - a complete CPython
#   prefix, not just an executable:
#     Windows  python/python.exe, python313.dll, include/Python.h, libs/python313.lib
#     Linux    bin/python3.13, include/python3.13/Python.h, lib/libpython3.13.so
#     macOS    bin/python3.13, include/python3.13/Python.h, lib/libpython3.13.dylib
#   Those are precisely the files find_package(Python COMPONENTS Development)
#   needs, which the python.org embeddable archive (Windows-only, no headers or
#   import library) cannot satisfy.
#
# Layout created by this module (git-ignored):
#   .workspace/cache/tools/python/3.13.18/python/   the distribution prefix
#
# Everything is pinned: version, release tag and the SHA-256 of each archive. A
# mismatching archive is deleted and fetched again rather than extracted.
# ==============================================================================

include_guard(GLOBAL)

# Keep in step with CORONA_PYTHON_VERSION in corona_venv.cmake; the patch level is
# whatever python-build-standalone published for that release tag.
set(CORONA_MANAGED_PYTHON_VERSION "3.13.18" CACHE STRING
    "CPython version provisioned when the host has none")
set(CORONA_MANAGED_PYTHON_RELEASE "20261124" CACHE STRING
    "python-build-standalone release tag that publishes CORONA_MANAGED_PYTHON_VERSION")

set(_CORONA_MANAGED_PYTHON_BASE_URL
    "https://github.com/astral-sh/python-build-standalone/releases/download/${CORONA_MANAGED_PYTHON_RELEASE}")

# corona_managed_python_target(<out_platform> <out_arch>)
# Maps the host onto the platform/architecture pair used by the asset table.
function(corona_managed_python_target OUT_PLATFORM OUT_ARCH)
    if(WIN32)
        set(_platform "windows")
    elseif(APPLE)
        set(_platform "macos")
    else()
        set(_platform "linux")
    endif()

    # CMAKE_SYSTEM_PROCESSOR describes the target and is only populated once a
    # project is configured. A `cmake -P` invocation - the asset table's own test -
    # sets neither it nor CMAKE_HOST_SYSTEM_PROCESSOR, so fall back to what the host
    # itself reports.
    set(_processor "${CMAKE_SYSTEM_PROCESSOR}")
    if("${_processor}" STREQUAL "")
        set(_processor "${CMAKE_HOST_SYSTEM_PROCESSOR}")
    endif()
    if("${_processor}" STREQUAL "")
        if(WIN32)
            set(_processor "$ENV{PROCESSOR_ARCHITECTURE}")
        else()
            execute_process(
                COMMAND uname -m
                OUTPUT_VARIABLE _processor
                ERROR_QUIET
                OUTPUT_STRIP_TRAILING_WHITESPACE)
        endif()
    endif()

    if("${_processor}" MATCHES "^(arm64|aarch64|ARM64)$")
        set(_arch "aarch64")
    elseif("${_processor}" MATCHES "^(x86_64|amd64|AMD64|x64)$")
        set(_arch "x86_64")
    else()
        set(_arch "${_processor}")
    endif()

    set(${OUT_PLATFORM} "${_platform}" PARENT_SCOPE)
    set(${OUT_ARCH} "${_arch}" PARENT_SCOPE)
endfunction()

# corona_managed_python_asset(<platform> <arch> <out_name> <out_sha256>)
# The pinned archive for one target, or an empty name when none is published. The
# digests were taken from the release that ships CORONA_MANAGED_PYTHON_VERSION.
function(corona_managed_python_asset PLATFORM ARCH OUT_NAME OUT_SHA256)
    set(_name "")
    set(_sha256 "")

    if(PLATFORM STREQUAL "windows" AND ARCH STREQUAL "x86_64")
        set(_name "cpython-${CORONA_MANAGED_PYTHON_VERSION}+${CORONA_MANAGED_PYTHON_RELEASE}-x86_64-pc-windows-msvc-install_only.tar.gz")
        set(_sha256 "9c22438c8f107dc88505394a87a61aab3504d33d1ce4e22eb177381e5e9b244f")
    elseif(PLATFORM STREQUAL "linux" AND ARCH STREQUAL "x86_64")
        set(_name "cpython-${CORONA_MANAGED_PYTHON_VERSION}+${CORONA_MANAGED_PYTHON_RELEASE}-x86_64-unknown-linux-gnu-install_only.tar.gz")
        set(_sha256 "86ed5fcc8f99d3d85dad7336af68e914d9ce3559dc760dd6cf1f2d06df6601d5")
    elseif(PLATFORM STREQUAL "macos" AND ARCH STREQUAL "aarch64")
        set(_name "cpython-${CORONA_MANAGED_PYTHON_VERSION}+${CORONA_MANAGED_PYTHON_RELEASE}-aarch64-apple-darwin-install_only.tar.gz")
        set(_sha256 "ae7030747b3daddea6925f4e270918c5d977f0347fe5d03adae94ce3a630ed74")
    elseif(PLATFORM STREQUAL "macos" AND ARCH STREQUAL "x86_64")
        set(_name "cpython-${CORONA_MANAGED_PYTHON_VERSION}+${CORONA_MANAGED_PYTHON_RELEASE}-x86_64-apple-darwin-install_only.tar.gz")
        set(_sha256 "0c3b06cbceff2c45077eb81718e604893401365a394f16a7ac380e92ce150e41")
    endif()

    set(${OUT_NAME} "${_name}" PARENT_SCOPE)
    set(${OUT_SHA256} "${_sha256}" PARENT_SCOPE)
endfunction()

# corona_managed_python_dir(<repo_root> <out_dir>) - where the distribution lives.
# CORONA_MANAGED_PYTHON_DIR lets a host keep it outside the checkout (the same
# reason CORONA_VENV exists) or pre-seed it on an offline machine.
function(corona_managed_python_dir REPO_ROOT OUT_DIR)
    if(DEFINED CORONA_MANAGED_PYTHON_DIR AND NOT "${CORONA_MANAGED_PYTHON_DIR}" STREQUAL "")
        get_filename_component(_dir "${CORONA_MANAGED_PYTHON_DIR}" ABSOLUTE BASE_DIR "${REPO_ROOT}")
    else()
        set(_dir "${REPO_ROOT}/.workspace/cache/tools/python/${CORONA_MANAGED_PYTHON_VERSION}")
    endif()
    set(${OUT_DIR} "${_dir}" PARENT_SCOPE)
endfunction()

# corona_managed_python_interpreter(<root> <out_exe>) - the interpreter in a prefix.
function(corona_managed_python_interpreter ROOT OUT_EXE)
    if(WIN32)
        set(_exe "${ROOT}/python/python.exe")
    else()
        set(_exe "${ROOT}/python/bin/python3.13")
    endif()
    set(${OUT_EXE} "${_exe}" PARENT_SCOPE)
endfunction()

# corona_ensure_managed_python(<repo_root> <out_interpreter>)
# Returns a usable CPython prefix, downloading the pinned distribution when absent.
function(corona_ensure_managed_python REPO_ROOT OUT_PYTHON)
    set(${OUT_PYTHON} "" PARENT_SCOPE)

    corona_managed_python_target(_platform _arch)
    corona_managed_python_asset("${_platform}" "${_arch}" _asset _sha256)
    if(_asset STREQUAL "")
        message(STATUS
            "[Python] No pinned CPython ${CORONA_MANAGED_PYTHON_VERSION} for ${_platform}/${_arch}.")
        return()
    endif()

    corona_managed_python_dir("${REPO_ROOT}" _root)
    corona_managed_python_interpreter("${_root}" _python)

    if(EXISTS "${_python}")
        set(${OUT_PYTHON} "${_python}" PARENT_SCOPE)
        return()
    endif()

    # The archive name contains "+", which GitHub only serves when encoded.
    string(REPLACE "+" "%2B" _url_asset "${_asset}")
    set(_url "${_CORONA_MANAGED_PYTHON_BASE_URL}/${_url_asset}")
    set(_archive "${_root}/${_asset}")

    # corona_venv.cmake defines CORONA_PYTHON_VERSION; a cmake -P invocation (this
    # module's own test) may not have included it, so name the version we target.
    if("${CORONA_PYTHON_VERSION}" STREQUAL "")
        set(_corona_target_version "${CORONA_MANAGED_PYTHON_VERSION}")
    else()
        set(_corona_target_version "${CORONA_PYTHON_VERSION}")
    endif()

    file(MAKE_DIRECTORY "${_root}")
    message(STATUS
        "[Python] No CPython ${_corona_target_version} found on this host; downloading "
        "python-build-standalone ${CORONA_MANAGED_PYTHON_VERSION} (${_platform}/${_arch}).")

    # Two attempts: a partial or corrupted download fails the digest check, not the
    # extraction, so retrying is safe and is what makes this reliable on links that
    # stall mid-transfer.
    set(_downloaded FALSE)
    foreach(_attempt RANGE 1 2)
        file(DOWNLOAD "${_url}" "${_archive}"
            EXPECTED_HASH "SHA256=${_sha256}"
            STATUS _download_status
            SHOW_PROGRESS)
        list(GET _download_status 0 _download_code)
        if(_download_code EQUAL 0 AND EXISTS "${_archive}")
            set(_downloaded TRUE)
            break()
        endif()
        list(GET _download_status 1 _download_message)
        message(WARNING
            "[Python] Download attempt ${_attempt} failed (${_download_message}); retrying.")
        file(REMOVE "${_archive}")
    endforeach()

    if(NOT _downloaded)
        message(FATAL_ERROR
            "[Python] Could not download CPython ${CORONA_MANAGED_PYTHON_VERSION} from\n"
            "  ${_url}\n"
            "  Place the archive at ${_archive} manually, or install CPython "
            "${_corona_target_version} and configure with -DCORONA_PYTHON=<path>.")
    endif()

    message(STATUS "[Python] Extracting ${_asset}")
    file(ARCHIVE_EXTRACT INPUT "${_archive}" DESTINATION "${_root}")
    file(REMOVE "${_archive}")

    if(NOT EXISTS "${_python}")
        message(FATAL_ERROR
            "[Python] ${_python} is missing after extracting ${_asset}.\n"
            "  Delete ${_root} and re-run the configure step.")
    endif()
    set(${OUT_PYTHON} "${_python}" PARENT_SCOPE)
endfunction()
