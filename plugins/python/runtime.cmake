# The plugin owns the interpreter, standard library, extension modules and DLLs.
function(corona_deploy_python_runtime target_name)
    set(_CORONA_DEPS)
    if(WIN32 AND Python_BASE_PREFIX)
        set(_CORONA_PY_DLL_DIRS "${Python_BASE_PREFIX}" "${Python_BASE_PREFIX}/DLLs"
                               "${Python_BASE_PREFIX}/Library/bin")
        foreach(_corona_py_dll_dir IN LISTS _CORONA_PY_DLL_DIRS)
            file(GLOB _corona_py_files "${_corona_py_dll_dir}/*.dll" "${_corona_py_dll_dir}/*.pdb")
            list(APPEND _CORONA_DEPS ${_corona_py_files})
        endforeach()
    endif()

    if(_CORONA_DEPS)
        list(REMOVE_DUPLICATES _CORONA_DEPS)
        set_property(TARGET ${target_name} PROPERTY INTERFACE_CORONA_RUNTIME_DEPS "${_CORONA_DEPS}")
        corona_install_runtime_deps(${target_name})
    endif()
    set(_CORONA_DESTINATION_DIR "$<TARGET_FILE_DIR:${target_name}>")
    include("${CORONA_BUILD_TOOLS_DIR}/cmake/corona_python_layout.cmake")
    corona_python_layout(_CORONA_PY_ENV_DIR _CORONA_PY_STDLIB_REL _CORONA_PY_EXT_MODULES_REL)

    if(_CORONA_PY_ENV_DIR STREQUAL "")
        message(WARNING
            "[Corona:RuntimeDeps] Python environment unresolved; skipping the packaged runtime")
    else()
        set(_CORONA_PY_STDLIB_DIR "${_CORONA_PY_ENV_DIR}/${_CORONA_PY_STDLIB_REL}")
        set(_CORONA_PY_EXT_MODULES_DIR "${_CORONA_PY_ENV_DIR}/${_CORONA_PY_EXT_MODULES_REL}")
        set(_CORONA_PY_RUNTIME_DIR "${_CORONA_DESTINATION_DIR}/python-runtime")

        # (source|relative destination). CMake lists cannot hold pairs; the
        # separator never appears in a path handed to this block.
        set(_CORONA_PY_ROOTS)
        if(EXISTS "${_CORONA_PY_STDLIB_DIR}")
            list(APPEND _CORONA_PY_ROOTS "${_CORONA_PY_STDLIB_DIR}|${_CORONA_PY_STDLIB_REL}")
        endif()
        # A nested lib-dynload is already part of the stdlib root.
        if(_CORONA_PY_EXT_MODULES_REL STREQUAL "DLLs" AND EXISTS "${_CORONA_PY_EXT_MODULES_DIR}")
            list(APPEND _CORONA_PY_ROOTS "${_CORONA_PY_EXT_MODULES_DIR}|${_CORONA_PY_EXT_MODULES_REL}")
        endif()

        set(_CORONA_PY_ROOT_ARGS)
        set(_CORONA_PY_FALLBACK_COMMANDS)
        foreach(_corona_py_root IN LISTS _CORONA_PY_ROOTS)
            string(REPLACE "|" ";" _corona_py_pair "${_corona_py_root}")
            list(GET _corona_py_pair 0 _corona_py_source)
            list(GET _corona_py_pair 1 _corona_py_dest_rel)
            list(APPEND _CORONA_PY_ROOT_ARGS --root "${_corona_py_source}" "${_corona_py_dest_rel}")
            list(APPEND _CORONA_PY_FALLBACK_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
                    "${_corona_py_source}" "${_CORONA_PY_RUNTIME_DIR}/${_corona_py_dest_rel}")
        endforeach()

        # The interpreter shared library lives outside the stdlib tree
        # (env/lib), so it needs its own copy step. Shipping it next to the
        # deployed stdlib plus the BUILD_RPATH below is what lets a relocated
        # POSIX build find the interpreter at all.
        set(_CORONA_PY_SHARED_COMMANDS)
        if(NOT WIN32)
            if(APPLE)
                file(GLOB _CORONA_PY_SHARED_LIBS "${_CORONA_PY_ENV_DIR}/lib/libpython*.dylib")
            else()
                file(GLOB _CORONA_PY_SHARED_LIBS "${_CORONA_PY_ENV_DIR}/lib/libpython*.so*")
            endif()
            if(_CORONA_PY_SHARED_LIBS)
                list(APPEND _CORONA_PY_SHARED_COMMANDS
                    COMMAND ${CMAKE_COMMAND} -E make_directory "${_CORONA_PY_RUNTIME_DIR}/lib"
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        ${_CORONA_PY_SHARED_LIBS} "${_CORONA_PY_RUNTIME_DIR}/lib")
            endif()
            if(APPLE)
                set(_corona_py_origin "@loader_path")
            else()
                set(_corona_py_origin "$ORIGIN")
            endif()
            # Keep the build-tree RPATH CMake already computed and add the
            # deployed location; the build tree has the environment, a
            # relocated one only has this copy.
            set_property(TARGET ${target_name} APPEND PROPERTY
                BUILD_RPATH "${_corona_py_origin}/python-runtime/lib")
        endif()

        if(NOT _CORONA_PY_ROOTS)
            message(WARNING
                "[Corona:RuntimeDeps] Python runtime directories are incomplete: ${_CORONA_PY_ENV_DIR}")
        else()
            # requirements.txt lists the dev environment's tooling packages
            # (numpy, Pillow) and is validated by check_pip_modules; the
            # runtime has its own list so the engine only ships the standard
            # library unless a script explicitly needs more.
            set(_CORONA_PY_REQUIREMENTS
                "${CORONA_EMBEDDED_PYTHON_SOURCE_DIR}/runtime-requirements.txt")
            set(_CORONA_PY_REQUIREMENTS_ARGS)
            if(EXISTS "${_CORONA_PY_REQUIREMENTS}")
                list(APPEND _CORONA_PY_REQUIREMENTS_ARGS --requirements "${_CORONA_PY_REQUIREMENTS}")
            else()
                message(WARNING
                    "[Corona:RuntimeDeps] Python requirements file missing; deploying the whole environment")
            endif()

            set(_CORONA_PY_DEPLOY_SCRIPT "${CORONA_BUILD_SCRIPTS_DIR}/deploy_python_runtime.py")
            if(EXISTS "${_CORONA_PY_DEPLOY_SCRIPT}")
                set_property(TARGET ${target_name} APPEND PROPERTY LINK_DEPENDS "${_CORONA_PY_DEPLOY_SCRIPT}")
                if(EXISTS "${_CORONA_PY_REQUIREMENTS}")
                    set_property(TARGET ${target_name} APPEND PROPERTY LINK_DEPENDS "${_CORONA_PY_REQUIREMENTS}")
                endif()
                # The standard library is ~2 GB / 53k files, and
                # copy_directory_if_different compares file contents on every
                # build. The script keeps a size+mtime manifest and only
                # copies what changed; an unchanged tree costs one stat per
                # file.
                add_custom_command(
                    TARGET ${target_name}
                    POST_BUILD
                    COMMAND "${Python_EXECUTABLE}" "${_CORONA_PY_DEPLOY_SCRIPT}"
                        ${_CORONA_PY_ROOT_ARGS}
                        --destination "${_CORONA_PY_RUNTIME_DIR}"
                        ${_CORONA_PY_REQUIREMENTS_ARGS}
                    ${_CORONA_PY_SHARED_COMMANDS}
                    COMMENT "[Corona:RuntimeDeps] Deploy Python runtime (incremental) -> ${target_name}"
                    VERBATIM
                )
            else()
                add_custom_command(
                    TARGET ${target_name}
                    POST_BUILD
                    ${_CORONA_PY_FALLBACK_COMMANDS}
                    ${_CORONA_PY_SHARED_COMMANDS}
                    COMMENT "[Corona:RuntimeDeps] Deploy Python standard library and modules (full) -> ${target_name}"
                    VERBATIM
                )
            endif()
        endif()

        # CPython extension modules (.pyd) live in python-runtime/DLLs and
        # search their own directory for support DLLs such as libssl/libffi.
        # The plugin root still needs python313.dll for the module loader, so
        # keep that copy and additionally place the Python DLL set where
        # extension imports expect it.
        if(WIN32 AND _CORONA_DEPS)
            set(_CORONA_PY_RUNTIME_DLLS ${_CORONA_DEPS})
            list(FILTER _CORONA_PY_RUNTIME_DLLS INCLUDE REGEX "\\.dll$")
            if(_CORONA_PY_RUNTIME_DLLS)
                add_custom_command(
                    TARGET ${target_name}
                    POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E make_directory
                        "${_CORONA_PY_RUNTIME_DIR}/DLLs"
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        ${_CORONA_PY_RUNTIME_DLLS}
                        "${_CORONA_PY_RUNTIME_DIR}/DLLs"
                    COMMENT "[Corona:RuntimeDeps] Copy Python support DLLs into runtime DLLs -> ${target_name}"
                    VERBATIM
                )
            endif()
        endif()
    endif()
endfunction()
