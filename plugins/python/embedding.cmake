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

file(TO_CMAKE_PATH "${Python_BASE_PREFIX}" Python_BASE_PREFIX)
if(WIN32)
    # CMake 4.0 refreshes the import library on a version switch but can retain
    # the previous DLL as the runtime location of Python::Python.
    unset(_Python_RUNTIME_LIBRARY_RELEASE CACHE)
    unset(_Python_RUNTIME_LIBRARY_DEBUG CACHE)
    # Some Windows distributions keep Python.h under include/python.
    find_path(Python_INCLUDE_DIR Python.h PATHS "${Python_BASE_PREFIX}/include"
              PATH_SUFFIXES python NO_DEFAULT_PATH NO_CACHE)
endif()
find_package(Python ${Python_VERSION} EXACT COMPONENTS Interpreter Development REQUIRED)
include(corona_python_layout)
corona_python_layout(_CORONA_PY_HOME _CORONA_PY_STDLIB_REL _CORONA_PY_EXT_MODULES_REL)

# Helper: render a CMake path as a C string literal body
#
# `corona_c_string_path(INPUT out_var)`
#
# CMake always stores paths with forward slashes, but a literal handed to Win32
# through std::filesystem is expected in native form, so Windows also gets the
# separator conversion. POSIX keeps its forward slashes and only needs escaping;
# converting them would produce paths like "\usr\local" that no runtime accepts.
# ------------------------------------------------------------------------------
function(corona_c_string_path INPUT OUT_VAR)
    set(_val "${INPUT}")

    if(WIN32)
        string(REPLACE "/" "\\" _val "${_val}")
    endif()

    # Escape for a C string literal: backslashes first, then quotes.
    string(REPLACE "\\" "\\\\" _val "${_val}")
    string(REPLACE "\"" "\\\"" _val "${_val}")

    set(${OUT_VAR} "${_val}" PARENT_SCOPE)
endfunction()

set(_CORONA_PY_VERSION "${Python_VERSION_MAJOR}.${Python_VERSION_MINOR}")
corona_c_string_path("${_CORONA_PY_HOME}" _CORONA_PY_HOME_ESC)
corona_c_string_path("${_CORONA_PY_VERSION}" _CORONA_PY_VERSION_ESC)

# Only the plugin and the path resolution tests consume these definitions.
add_library(corona_python_paths INTERFACE)
set_property(TARGET corona_python_paths PROPERTY CORONA_PYTHON_PREFIX "${Python_BASE_PREFIX}")
target_compile_definitions(corona_python_paths INTERFACE
    CORONA_PYTHON_HOME_DIR=\"${_CORONA_PY_HOME_ESC}\"
    $<$<PLATFORM_ID:Windows>:CORONA_PYTHON_STDLIB_REL=\"${_CORONA_PY_STDLIB_REL}\">
    $<$<PLATFORM_ID:Windows>:CORONA_PYTHON_EXT_MODULES_REL=\"${_CORONA_PY_EXT_MODULES_REL}\">
    CORONA_PYTHON_VERSION=\"${_CORONA_PY_VERSION_ESC}\"
)
add_library(corona_python_embed INTERFACE)
target_link_libraries(corona_python_embed INTERFACE Python::Python)
