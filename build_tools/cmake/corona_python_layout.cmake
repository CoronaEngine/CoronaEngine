# ==============================================================================
# corona_python_layout.cmake
#
# Purpose:
#   One definition of the CPython on-disk layout, shared by the compile-time
#   fallback paths (corona_compile_config) and by the runtime deployment
#   (corona_runtime_deps). Keeping a single source matters: the deployed tree and
#   the paths the interpreter is told to use must agree, or a packaged build
#   starts and then fails to find its standard library.
#
# Layouts:
#   Windows  Lib + DLLs, or lib/python + its lib-dynload subdirectory
#   POSIX    stdlib: lib/pythonX.Y  extension modules: lib/pythonX.Y/lib-dynload
#
#   A single deployed root covers extension modules located inside the stdlib.
#
# Inputs (from find_package(Python) in corona_python.cmake):
#   Python_BASE_PREFIX          - base installation that owns the runtime
#   Python_ROOT_DIR / Python_RUNTIME_LIBRARY_DIRS - fallback search locations
#   Python_VERSION_MAJOR / _MINOR
#
# Usage:
#   corona_python_layout(prefix_out stdlib_rel_out ext_modules_rel_out)
#
# Every output is empty when no interpreter environment could be resolved.
# ==============================================================================

include_guard(GLOBAL)

function(corona_python_layout OUT_PREFIX OUT_STDLIB_REL OUT_EXT_MODULES_REL)
    # The project runs in a virtual environment, which holds site-packages only.
    # The standard library, the extension modules and the shared runtime belong to
    # the base installation the venv was created from, so prefer that prefix.
    set(_prefix "${Python_ROOT_DIR}")
    if(DEFINED Python_BASE_PREFIX AND NOT "${Python_BASE_PREFIX}" STREQUAL "")
        set(_prefix "${Python_BASE_PREFIX}")
    elseif(WIN32 AND DEFINED Python_RUNTIME_LIBRARY_DIRS AND NOT Python_RUNTIME_LIBRARY_DIRS STREQUAL "")
        # On Windows CMake points this at the directory holding pythonXYY.dll,
        # which is the environment root for a plain prefix.
        set(_prefix "${Python_RUNTIME_LIBRARY_DIRS}")
    endif()

    if(_prefix STREQUAL "")
        set(${OUT_PREFIX} "" PARENT_SCOPE)
        set(${OUT_STDLIB_REL} "" PARENT_SCOPE)
        set(${OUT_EXT_MODULES_REL} "" PARENT_SCOPE)
        return()
    endif()

    if(WIN32)
        set(_stdlib_rel "Lib")
        set(_ext_modules_rel "DLLs")
        if(EXISTS "${_prefix}/lib/python/encodings/__init__.py" AND NOT EXISTS "${_prefix}/Lib/encodings/__init__.py")
            set(_stdlib_rel "lib/python")
            set(_ext_modules_rel "${_stdlib_rel}/lib-dynload")
        endif()
    else()
        set(_stdlib_rel "lib/python${Python_VERSION_MAJOR}.${Python_VERSION_MINOR}")
        set(_ext_modules_rel "${_stdlib_rel}/lib-dynload")
    endif()

    set(${OUT_PREFIX} "${_prefix}" PARENT_SCOPE)
    set(${OUT_STDLIB_REL} "${_stdlib_rel}" PARENT_SCOPE)
    set(${OUT_EXT_MODULES_REL} "${_ext_modules_rel}" PARENT_SCOPE)
endfunction()
