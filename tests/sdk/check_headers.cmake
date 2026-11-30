# Fails when a public SDK header pulls in something a consumer cannot have.
#
# Rules:
#   - `#include <corona/sdk/...>` is fine (the SDK's own headers).
#   - `#include <ktm/ktm.h>` is fine (the only public third-party dependency).
#   - Anything else containing a '/' is a leak: an engine-internal header or another dependency.
#   - Any quoted include is a leak: it would resolve relative to the source tree.
#
# Usage: cmake -DHEADER_DIR=<dir> -P check_headers.cmake

if(NOT HEADER_DIR)
    message(FATAL_ERROR "HEADER_DIR is required")
endif()

file(GLOB _headers "${HEADER_DIR}/*.h")
list(LENGTH _headers _count)
if(_count EQUAL 0)
    message(FATAL_ERROR "No public SDK headers found in ${HEADER_DIR}")
endif()

set(_violations "")
foreach(_header IN LISTS _headers)
    get_filename_component(_name "${_header}" NAME)
    file(STRINGS "${_header}" _lines)
    foreach(_line IN LISTS _lines)
        if(_line MATCHES "^[ \t]*#[ \t]*include[ \t]*\"")
            list(APPEND _violations "${_name}: quoted include: ${_line}")
        elseif(_line MATCHES "^[ \t]*#[ \t]*include[ \t]*<([^>]+)>")
            set(_target "${CMAKE_MATCH_1}")
            if(_target MATCHES "/")
                if(NOT _target MATCHES "^corona/sdk/" AND NOT _target STREQUAL "ktm/ktm.h")
                    list(APPEND _violations "${_name}: external include: ${_target}")
                endif()
            endif()
        endif()
    endforeach()
endforeach()

list(LENGTH _violations _bad)
if(NOT _bad EQUAL 0)
    foreach(_v IN LISTS _violations)
        message(SEND_ERROR "[sdk-headers] ${_v}")
    endforeach()
    message(FATAL_ERROR "[sdk-headers] ${_bad} leaking include(s) in ${HEADER_DIR}")
endif()

message(STATUS "[sdk-headers] ${_count} public headers, no leaking includes")
