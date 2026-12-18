# ==============================================================================
# corona_editor_sfx.cmake
#
# Standalone CMake script that builds the self-extracting editor installer.
#   cmake -DCORONA_SFX_... -P corona_editor_sfx.cmake
#
# Steps: install the `corona-editor` component into the staging directory with
# cmake --install, compress it with 7-Zip, then concatenate 7z.sfx + payload +
# sfx-config.txt into Setup.exe and verify that 7-Zip can list the result.
# ==============================================================================

foreach(_required IN ITEMS
        CORONA_SFX_BUILD_DIR CORONA_SFX_CONFIG CORONA_SFX_VERSION
        CORONA_SFX_OUT_DIR CORONA_SFX_SEVEN_ZIP_DIR CORONA_SFX_TEMPLATE_DIR)
    if(NOT DEFINED ${_required} OR "${${_required}}" STREQUAL "")
        message(FATAL_ERROR "[Corona:Package] ${_required} is required for the SFX package")
    endif()
endforeach()

set(_staging "${CORONA_SFX_OUT_DIR}/CoronaEngine-Editor-${CORONA_SFX_VERSION}-win64")
set(_work "${CORONA_SFX_OUT_DIR}/.sfx-work")
set(_setup "${CORONA_SFX_OUT_DIR}/CoronaEngine-Editor-${CORONA_SFX_VERSION}-win64-Setup.exe")
set(_seven_zip "${CORONA_SFX_SEVEN_ZIP_DIR}/7z.exe")
set(_seven_zip_sfx "${CORONA_SFX_SEVEN_ZIP_DIR}/7z.sfx")

if(NOT EXISTS "${_seven_zip}" OR NOT EXISTS "${_seven_zip_sfx}")
    message(FATAL_ERROR
        "[Corona:Package] 7-Zip not found in ${CORONA_SFX_SEVEN_ZIP_DIR} "
        "(need 7z.exe and 7z.sfx). Set -DCORONA_SEVEN_ZIP_DIR=<dir>.")
endif()

file(REMOVE_RECURSE "${_staging}" "${_work}")
file(REMOVE "${_setup}")
file(MAKE_DIRECTORY "${_work}")

message(STATUS "[Corona:Package] Installing the editor component into ${_staging}")
execute_process(
    COMMAND "${CMAKE_COMMAND}" --install "${CORONA_SFX_BUILD_DIR}"
            --config "${CORONA_SFX_CONFIG}" --component corona-editor
            --prefix "${_staging}"
    RESULT_VARIABLE _result)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "[Corona:Package] cmake --install failed with ${_result}")
endif()

message(STATUS "[Corona:Package] Compressing the editor payload with 7-Zip")
execute_process(
    COMMAND "${_seven_zip}" a -t7z -mx=7 -mmt=12 "${_work}/payload.7z" "*"
    WORKING_DIRECTORY "${_staging}"
    RESULT_VARIABLE _result)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "[Corona:Package] 7-Zip compression failed with ${_result}")
endif()

file(READ "${CORONA_SFX_TEMPLATE_DIR}/sfx-config.txt" _config)
file(WRITE "${_work}/sfx-config.txt" "${_config}")

# 7-Zip's SFX format: module, archive, config, in that order.
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E cat
            "${_seven_zip_sfx}" "${_work}/payload.7z" "${_work}/sfx-config.txt"
    OUTPUT_FILE "${_setup}"
    RESULT_VARIABLE _result)
if(NOT _result EQUAL 0 OR NOT EXISTS "${_setup}")
    message(FATAL_ERROR "[Corona:Package] Could not assemble the SFX installer (${_result})")
endif()

execute_process(
    COMMAND "${_seven_zip}" l "${_setup}"
    OUTPUT_VARIABLE _listing
    ERROR_QUIET
    RESULT_VARIABLE _result)
string(FIND "${_listing}" "corona_engine.exe" _engine_index)
if(NOT _result EQUAL 0 OR _engine_index EQUAL -1)
    message(FATAL_ERROR "[Corona:Package] SFX verification failed: 7-Zip cannot list corona_engine.exe")
endif()

message(STATUS "[Corona:Package] SFX installer created: ${_setup}")
message(STATUS "[Corona:Package] Staging directory kept at: ${_staging}")
