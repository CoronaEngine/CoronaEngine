# ============================================================================== 
# corona_runtime_deps.cmake
#
# Purpose:
#   Collect and install runtime dependencies (DLLs/PDBs) for executables.
#
# Overview:
#   1. Configure-time (`corona_configure_runtime_deps`): gather Python-related
#      runtime files and store them on the `CoronaEngine` target via the
#      `INTERFACE_CORONA_RUNTIME_DEPS` property.
#   2. Build-time (`corona_install_runtime_deps`): copy the collected files next
#      to any executable target that opts in, preserving the ability to reuse the
#      same dependency list for multiple consumers.
#
# Design highlights:
#   - Decouple collection from installation so the list can be reused.
#   - Store data on target properties instead of globals for easier extension.
#   - Keep the calls idempotent so repeated configuration updates overwrite with
#     the latest data.
# ============================================================================== 

include_guard(GLOBAL)

# Captured at include time: inside a function CMAKE_CURRENT_LIST_DIR resolves to
# the caller's directory (the example target), not to this file.
set(_CORONA_RUNTIME_DEPS_DIR "${CMAKE_CURRENT_LIST_DIR}")

# ------------------------------------------------------------------------------
# Function: copy one dependency target's runtime file next to an executable
# ------------------------------------------------------------------------------
function(corona_copy_runtime_files source_target target_name)
    if(NOT WIN32)
        return()
    endif()

    if(NOT TARGET ${target_name})
        message(FATAL_ERROR "corona_copy_runtime_files: target '${target_name}' does not exist")
    endif()

    if(NOT TARGET ${source_target})
        message(WARNING "corona_copy_runtime_files: dependency target '${source_target}' does not exist; skipping")
        return()
    endif()

    get_target_property(_corona_runtime_target_type ${source_target} TYPE)

    if(_corona_runtime_target_type STREQUAL "STATIC_LIBRARY"
       OR _corona_runtime_target_type STREQUAL "INTERFACE_LIBRARY"
       OR _corona_runtime_target_type STREQUAL "OBJECT_LIBRARY"
       OR _corona_runtime_target_type STREQUAL "UTILITY")
        return()
    endif()

    add_custom_command(
        TARGET ${target_name}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:${source_target}>"
            "$<TARGET_FILE_DIR:${target_name}>"
        COMMENT "[Corona:RuntimeDeps] Copy runtime target ${source_target} -> ${target_name}"
        VERBATIM
    )
endfunction()

# ------------------------------------------------------------------------------
# Function: install runtime dependencies to a target directory
# ------------------------------------------------------------------------------
function(corona_install_runtime_deps target_name)
    # Retrieve the collected dependency list stored on the core library
    get_target_property(_CORONA_DEPS CoronaEngine INTERFACE_CORONA_RUNTIME_DEPS)

    if(NOT _CORONA_DEPS)
        message(STATUS "[Corona:RuntimeDeps] No INTERFACE_CORONA_RUNTIME_DEPS; skipping file list copy")
    endif()

    set(_CORONA_DESTINATION_DIR "$<TARGET_FILE_DIR:${target_name}>")

    set(_CORONA_PY_COPY "${CORONA_BUILD_SCRIPTS_DIR}/copy_files.py")

    if(_CORONA_DEPS AND EXISTS "${_CORONA_PY_COPY}" AND DEFINED Python_EXECUTABLE)
        set(_CORONA_DEPS_DIR "${CMAKE_BINARY_DIR}/runtime_deps")
        file(MAKE_DIRECTORY "${_CORONA_DEPS_DIR}")
        string(MD5 _corona_target_hash "${target_name}")
        set(_CORONA_DEPS_LIST "${_CORONA_DEPS_DIR}/${_corona_target_hash}.txt")
        file(WRITE "${_CORONA_DEPS_LIST}" "")

        foreach(_corona_dep_file IN LISTS _CORONA_DEPS)
            file(APPEND "${_CORONA_DEPS_LIST}" "${_corona_dep_file}\n")
        endforeach()

        add_custom_command(
            TARGET      ${target_name}
            POST_BUILD
            COMMAND     "${Python_EXECUTABLE}" "${_CORONA_PY_COPY}" --dest "${_CORONA_DESTINATION_DIR}" --list "${_CORONA_DEPS_LIST}"
            COMMENT     "[Corona:RuntimeDeps] Copy Corona runtime dependencies to target directory -> ${target_name}"
            VERBATIM
        )
    elseif(_CORONA_DEPS)
        if(NOT EXISTS "${_CORONA_PY_COPY}")
            message(STATUS "[Corona:RuntimeDeps] Python copy script not found; falling back to copy_if_different")
        else()
            message(STATUS "[Corona:RuntimeDeps] Python not available; falling back to copy_if_different")
        endif()

        add_custom_command(
            TARGET      ${target_name}
            POST_BUILD
            COMMAND     ${CMAKE_COMMAND} -E copy_if_different ${_CORONA_DEPS} "${_CORONA_DESTINATION_DIR}"
            COMMENT     "[Corona:RuntimeDeps] Copy runtime deps (fallback) -> ${target_name}"
            VERBATIM
        )
    endif()

    # Deploy the Python runtime beside the executable. corona_python_layout owns
    # the on-disk layout; this block only decides which source trees feed it.
    # On Windows the stdlib (Lib/) and the extension modules (DLLs/) are
    # siblings; on POSIX lib-dynload/ already sits inside lib/pythonX.Y/, so one
    # root covers both. The deployed shape must match what
    # python_path_config.cpp resolves, or a relocated build starts without a
    # standard library.
    if(DEFINED Python_EXECUTABLE)
        include("${_CORONA_RUNTIME_DEPS_DIR}/corona_python_layout.cmake")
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
            if(WIN32 AND EXISTS "${_CORONA_PY_EXT_MODULES_DIR}")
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
                file(GLOB _CORONA_PY_SHARED_LIBS "${_CORONA_PY_ENV_DIR}/lib/libpython*.so*")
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
        endif()
    endif()

    if(CORONA_ENABLE_CEF)
        if(NOT CEF_AVAILABLE OR NOT DEFINED CEF_ROOT OR CEF_ROOT STREQUAL "")
            message(FATAL_ERROR
                "[Corona:RuntimeDeps] CEF runtime copy requires CEF_ROOT from the Conan cef-binary package.")
        endif()

        set(_CORONA_CEF_BIN_DIR "${CEF_ROOT}/$<IF:$<CONFIG:Debug>,Debug,Release>")
        set(_CORONA_CEF_RES_DIR "${CEF_ROOT}/Resources")

        # CEF expects locales/, .pak and .dat files next to the exe. The distribution ships 220
        # locale packs (~48 MB) while the engine pins a single locale
        # (settings.locale = "zh-CN" in src/systems/ui/cef/cef_client.cpp), so copy the resource
        # files without locales/ and then only the packs that can actually be selected. en-US is
        # kept because it is CEF's own documented fallback locale.
        file(GLOB _CORONA_CEF_RES_ENTRIES "${_CORONA_CEF_RES_DIR}/*")
        set(_CORONA_CEF_RES_KEPT)
        foreach(_entry IN LISTS _CORONA_CEF_RES_ENTRIES)
            get_filename_component(_entry_name "${_entry}" NAME)
            if(NOT _entry_name STREQUAL "locales")
                list(APPEND _CORONA_CEF_RES_KEPT "${_entry}")
            endif()
        endforeach()

        set(_CORONA_CEF_KEPT_LOCALES zh-CN en-US)
        set(_CORONA_CEF_LOCALE_PAKS)
        foreach(_locale IN LISTS _CORONA_CEF_KEPT_LOCALES)
            if(EXISTS "${_CORONA_CEF_RES_DIR}/locales/${_locale}.pak")
                list(APPEND _CORONA_CEF_LOCALE_PAKS "${_CORONA_CEF_RES_DIR}/locales/${_locale}.pak")
            else()
                message(WARNING "[Corona:RuntimeDeps] CEF locale pack missing: ${_locale}.pak")
            endif()
        endforeach()

        # Copy CEF runtime files next to the exe. Debug uses CEF Debug binaries;
        # Release, RelWithDebInfo, and MinSizeRel use the Release runtime.
        add_custom_command(TARGET ${target_name} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
                "${_CORONA_CEF_BIN_DIR}"
                "${_CORONA_DESTINATION_DIR}"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${_CORONA_CEF_RES_KEPT}
                "${_CORONA_DESTINATION_DIR}"
                COMMAND ${CMAKE_COMMAND} -E make_directory
                "${_CORONA_DESTINATION_DIR}/locales"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${_CORONA_CEF_LOCALE_PAKS}
                "${_CORONA_DESTINATION_DIR}/locales"
        )
    endif()

    # CEF also ships vulkan-1.dll. Deploy our Conan loader last so the final
    # runtime matches the package linked by Ocarina and used by Horizon/Volk.
    horizon_install_vulkan_runtime(${target_name})

endfunction()

# ------------------------------------------------------------------------------
# Function: collect runtime dependencies during configuration
# ------------------------------------------------------------------------------
# Copy the shared libraries this executable actually links, including imported SHARED
# targets that arrive through a private link chain (FFmpeg, the Vulkan loader).
# corona_install_runtime_deps copies the engine-owned dependency list, which does not
# include every Conan-provided DLL; this closes that gap without hard-coded paths.
function(corona_copy_target_runtime_dlls target_name)
    if(NOT WIN32)
        return()
    endif()
    if(NOT TARGET ${target_name})
        message(FATAL_ERROR "corona_copy_target_runtime_dlls: target '${target_name}' does not exist")
    endif()

    add_custom_command(
        TARGET ${target_name}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target_name}>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_RUNTIME_DLLS:${target_name}>"
            "$<TARGET_FILE_DIR:${target_name}>"
        COMMAND_EXPAND_LISTS
        COMMENT "[Corona:RuntimeDeps] Copy shared runtime DLLs -> ${target_name}"
        VERBATIM)
endfunction()


function(corona_configure_runtime_deps target_name)
    if(NOT TARGET ${target_name})
        message(WARNING "[Corona:RuntimeDeps] Target ${target_name} does not exist; cannot configure runtime dependencies.")
        return()
    endif()

    set(_CORONA_ALL_DEPS)
    if(DEFINED Python_EXECUTABLE)
        get_filename_component(_CORONA_PY_ENV_DIR "${Python_EXECUTABLE}" DIRECTORY)
        set(_CORONA_PY_DLL_DIRS "${_CORONA_PY_ENV_DIR}")
        if(DEFINED Python_RUNTIME_LIBRARY_DIRS
           AND EXISTS "${Python_RUNTIME_LIBRARY_DIRS}/Lib")
            list(PREPEND _CORONA_PY_DLL_DIRS "${Python_RUNTIME_LIBRARY_DIRS}")
        endif()
        list(APPEND _CORONA_PY_DLL_DIRS "${_CORONA_PY_ENV_DIR}/DLLs")
        foreach(_corona_py_dll_dir IN LISTS _CORONA_PY_DLL_DIRS)
            file(GLOB _corona_py_dlls "${_corona_py_dll_dir}/*.dll")
            file(GLOB _corona_py_pdbs "${_corona_py_dll_dir}/*.pdb")
            list(APPEND _CORONA_PY_DLLS ${_corona_py_dlls})
            list(APPEND _CORONA_PY_PDBS ${_corona_py_pdbs})
        endforeach()
        # Conda keeps native runtime dependencies such as OpenSSL in Library/bin,
        # beside the Python DLLs in DLLs.
        file(GLOB _CORONA_CONDA_DLLS "${_CORONA_PY_ENV_DIR}/Library/bin/*.dll")
        file(GLOB _CORONA_CONDA_PDBS "${_CORONA_PY_ENV_DIR}/Library/bin/*.pdb")
        list(APPEND _CORONA_PY_DLLS ${_CORONA_CONDA_DLLS})
        list(APPEND _CORONA_PY_PDBS ${_CORONA_CONDA_PDBS})
        if(_CORONA_PY_DLLS)
            list(APPEND _CORONA_ALL_DEPS ${_CORONA_PY_DLLS})
        endif()
        if(_CORONA_PY_PDBS)
            list(APPEND _CORONA_ALL_DEPS ${_CORONA_PY_PDBS})
        endif()
    endif()

    if(NOT _CORONA_ALL_DEPS)
        message(WARNING "[Corona:RuntimeDeps] No runtime files collected (Python).")
        return()
    endif()

    list(REMOVE_DUPLICATES _CORONA_ALL_DEPS)
    set_target_properties(${target_name} PROPERTIES INTERFACE_CORONA_RUNTIME_DEPS "${_CORONA_ALL_DEPS}")
    message(STATUS "[Corona:RuntimeDeps] Collected ${target_name} files: ${_CORONA_ALL_DEPS}")
endfunction()
