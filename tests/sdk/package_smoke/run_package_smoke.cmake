# Installed shared-SDK package smoke. Run by CTest only in CORONA_SDK_SHARED builds.
set(_required_vars BUILD_DIR CONFIG GENERATOR C_COMPILER MULTI_CONFIG
                   PYTHON_EXECUTABLE SOURCE_DIR INSTALL_DIR)
if(WIN32)
    list(APPEND _required_vars VC_ROOT SDK_ROOT SDK_VERSION MT RC_COMPILER)
endif()
foreach(_required IN LISTS _required_vars)
    if(NOT DEFINED ${_required} OR "${${_required}}" STREQUAL "")
        message(FATAL_ERROR "missing required variable ${_required}")
    endif()
endforeach()

if(WIN32)
    # CTest may be launched outside a Visual Studio developer prompt. Reconstruct the
    # MSVC/SDK include and library environment from the compiler CMake selected.
    set(_vc_include "${VC_ROOT}/include")
    set(_sdk_include_root "${SDK_ROOT}/Include/${SDK_VERSION}")
    set(_sdk_lib_root "${SDK_ROOT}/Lib/${SDK_VERSION}")
    set(ENV{INCLUDE} "${_vc_include};${_sdk_include_root}/ucrt;${_sdk_include_root}/shared;${_sdk_include_root}/um")
    set(ENV{LIB} "${VC_ROOT}/lib/x64;${_sdk_lib_root}/ucrt/x64;${_sdk_lib_root}/um/x64")
    get_filename_component(_compiler_dir "${C_COMPILER}" DIRECTORY)
    set(ENV{PATH} "${_compiler_dir};${SDK_ROOT}/bin/${SDK_VERSION}/x64;$ENV{PATH}")
endif()

set(_install_demo "${INSTALL_DIR}")
set(_consumer_build "${INSTALL_DIR}/consumer-build")
file(REMOVE_RECURSE "${_install_demo}")

execute_process(
    COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}"
            --config "${CONFIG}" --component corona-sdk --prefix "${_install_demo}"
    RESULT_VARIABLE _result
    OUTPUT_VARIABLE _output
    ERROR_VARIABLE _error)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "SDK install failed (${_result}):\n${_output}\n${_error}")
endif()

if(WIN32)
    set(_sdk_library_files bin/corona_sdk.dll lib/corona_sdk.lib)
elseif(APPLE)
    set(_sdk_library_files lib/libcorona_sdk.dylib)
else()
    set(_sdk_library_files lib/libcorona_sdk.so)
endif()
foreach(_must_exist include/CoronaEngineC.h ${_sdk_library_files})
    if(NOT EXISTS "${_install_demo}/${_must_exist}")
        message(FATAL_ERROR "shared SDK package is missing ${_must_exist}")
    endif()
endforeach()
foreach(_must_not_exist include/CoronaEngine.h include/ktm)
    if(EXISTS "${_install_demo}/${_must_not_exist}")
        message(FATAL_ERROR "shared SDK package must not contain ${_must_not_exist}")
    endif()
endforeach()
file(GLOB _installed_include_entries RELATIVE "${_install_demo}/include"
     "${_install_demo}/include/*")
if(NOT _installed_include_entries STREQUAL "CoronaEngineC.h")
    message(FATAL_ERROR
        "shared SDK include/ must contain only CoronaEngineC.h, found: ${_installed_include_entries}")
endif()

set(_consumer_configure "${CMAKE_COMMAND}" -S "${SOURCE_DIR}" -B "${_consumer_build}"
    -G "${GENERATOR}" "-DCMAKE_PREFIX_PATH=${_install_demo}"
    "-DCMAKE_C_COMPILER=${C_COMPILER}")
if(DEFINED MAKE_PROGRAM AND NOT MAKE_PROGRAM STREQUAL "")
    list(APPEND _consumer_configure "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}")
endif()
if(WIN32)
    list(APPEND _consumer_configure
        "-DCMAKE_MT=${MT}"
        "-DCMAKE_RC_COMPILER=${RC_COMPILER}")
endif()
if(MULTI_CONFIG)
    list(APPEND _consumer_configure "-DCMAKE_CONFIGURATION_TYPES=${CONFIG}")
else()
    list(APPEND _consumer_configure "-DCMAKE_BUILD_TYPE=${CONFIG}")
endif()
execute_process(
    COMMAND ${_consumer_configure}
    RESULT_VARIABLE _result
    OUTPUT_VARIABLE _output
    ERROR_VARIABLE _error)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "pure C consumer configure failed (${_result}):\n${_output}\n${_error}")
endif()

if(MULTI_CONFIG)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" --build "${_consumer_build}" --config "${CONFIG}"
        RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _error)
else()
    execute_process(
        COMMAND "${CMAKE_COMMAND}" --build "${_consumer_build}"
        RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _error)
endif()
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "pure C consumer build failed (${_result}):\n${_output}\n${_error}")
endif()

if(WIN32)
    set(_consumer_exe "${_consumer_build}/corona_sdk_c_consumer.exe")
else()
    set(_consumer_exe "${_consumer_build}/corona_sdk_c_consumer")
endif()
if(MULTI_CONFIG)
    file(GLOB_RECURSE _consumer_matches LIST_DIRECTORIES false "${_consumer_exe}")
    list(GET _consumer_matches 0 _consumer_exe)
endif()
if(NOT EXISTS "${_consumer_exe}")
    message(FATAL_ERROR "pure C consumer executable was not produced")
endif()

if(WIN32)
    set(ENV{PATH} "${_install_demo}/bin;${_install_demo}/lib;$ENV{PATH}")
elseif(APPLE)
    set(ENV{DYLD_LIBRARY_PATH} "${_install_demo}/lib;$ENV{DYLD_LIBRARY_PATH}")
else()
    set(ENV{LD_LIBRARY_PATH} "${_install_demo}/lib:${_install_demo}/bin:$ENV{LD_LIBRARY_PATH}")
endif()
# GPU modules and Slang builtins resolve relative to the executable. Stage
# both consumers alongside the installed runtime without touching system Python.
set(_bin "${_install_demo}/bin")
file(COPY "${_consumer_exe}" DESTINATION "${_bin}")
get_filename_component(_consumer_name "${_consumer_exe}" NAME)
set(_consumer_exe "${_bin}/${_consumer_name}")
execute_process(
    COMMAND "${PYTHON_EXECUTABLE}" -c
        "import sys; print(sys._base_executable); print(sys.base_prefix)"
    OUTPUT_VARIABLE _python_info OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY)
string(REPLACE "\r" "" _python_info "${_python_info}")
string(REPLACE "\n" ";" _python_info "${_python_info}")
list(GET _python_info 0 _base_python)
list(GET _python_info 1 _python_home)
get_filename_component(_python_name "${_base_python}" NAME)
file(COPY "${_base_python}" DESTINATION "${_bin}" FOLLOW_SYMLINK_CHAIN)
if(WIN32)
    set(ENV{PATH} "${_python_home};$ENV{PATH}")
endif()
execute_process(
    COMMAND "${_consumer_exe}"
    WORKING_DIRECTORY "${_install_demo}/bin"
    RESULT_VARIABLE _result
    OUTPUT_VARIABLE _output
    ERROR_VARIABLE _error
    TIMEOUT 120)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "pure C consumer run failed (${_result}):\n${_output}\n${_error}")
endif()
message(STATUS "${_output}")

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "PYTHONHOME=${_python_home}"
            "${_bin}/${_python_name}" "${SOURCE_DIR}/ctypes_smoke.py" "${_install_demo}"
    WORKING_DIRECTORY "${_install_demo}/bin"
    RESULT_VARIABLE _result
    OUTPUT_VARIABLE _output
    ERROR_VARIABLE _error
    TIMEOUT 120)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "ctypes smoke failed (${_result}):\n${_output}\n${_error}")
endif()
message(STATUS "${_output}")
