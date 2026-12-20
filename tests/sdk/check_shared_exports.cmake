# Verify that the shared SDK exposes only the stable C ABI entry points.
if(NOT DEFINED DUMPBIN OR "${DUMPBIN}" STREQUAL "" OR NOT DEFINED DLL OR "${DLL}" STREQUAL "")
    message(FATAL_ERROR "DUMPBIN and DLL are required")
endif()

execute_process(
    COMMAND "${DUMPBIN}" /NOLOGO /EXPORTS "${DLL}"
    RESULT_VARIABLE _result
    OUTPUT_VARIABLE _output
    ERROR_VARIABLE _error)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "dumpbin failed (${_result}):\n${_output}\n${_error}")
endif()

string(REPLACE "\r" "" _output "${_output}")
string(REPLACE "\n" ";" _lines "${_output}")
set(_count 0)
set(_unexpected "")
foreach(_line IN LISTS _lines)
    if(_line MATCHES "^ +[0-9]+ +[0-9A-Fa-f]+ +[0-9A-Fa-f]+ +([^ ]+)")
        set(_name "${CMAKE_MATCH_1}")
        math(EXPR _count "${_count} + 1")
        if(NOT _name MATCHES "^ce_")
            list(APPEND _unexpected "${_name}")
        endif()
    endif()
endforeach()

if(_count EQUAL 0)
    message(FATAL_ERROR "no exports found in ${DLL}")
endif()
if(DEFINED EXPECTED_COUNT AND NOT "${EXPECTED_COUNT}" STREQUAL "")
    if(NOT _count EQUAL EXPECTED_COUNT)
        message(FATAL_ERROR
            "expected ${EXPECTED_COUNT} ce_* exports, found ${_count} in ${DLL}")
    endif()
endif()
if(_unexpected)
    list(JOIN _unexpected ", " _unexpected_text)
    message(FATAL_ERROR "shared SDK exports non-C symbols: ${_unexpected_text}")
endif()
message(STATUS "verified ${_count} ce_* exports in ${DLL}")
