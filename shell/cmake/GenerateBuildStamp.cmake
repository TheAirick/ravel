# Generates RavelBuildStamp.h at build time, updating it only when the stamp changes
# so only BuildInfo.cpp recompiles when HEAD advances.

if(NOT DEFINED OUTPUT OR OUTPUT STREQUAL "")
    message(FATAL_ERROR "GenerateBuildStamp.cmake: OUTPUT is required")
endif()
if(NOT DEFINED SOURCE_DIR OR SOURCE_DIR STREQUAL "")
    message(FATAL_ERROR "GenerateBuildStamp.cmake: SOURCE_DIR is required")
endif()

set(_ts "")
if(DEFINED OVERRIDE_TIMESTAMP)
    string(STRIP "${OVERRIDE_TIMESTAMP}" _ts)
endif()

set(_rev "")
if(DEFINED OVERRIDE_REV)
    string(STRIP "${OVERRIDE_REV}" _rev)
endif()

if(_ts STREQUAL "" OR _rev STREQUAL "")
    find_program(GIT_EXECUTABLE git)
    if(GIT_EXECUTABLE)
        if(_ts STREQUAL "")
            execute_process(
                COMMAND "${GIT_EXECUTABLE}" log -1 --format=%ct
                WORKING_DIRECTORY "${SOURCE_DIR}"
                OUTPUT_VARIABLE _git_ts
                ERROR_QUIET
                OUTPUT_STRIP_TRAILING_WHITESPACE
                RESULT_VARIABLE _git_ts_rc
            )
            if(_git_ts_rc EQUAL 0)
                set(_ts "${_git_ts}")
            endif()
        endif()
        if(_rev STREQUAL "")
            execute_process(
                COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
                WORKING_DIRECTORY "${SOURCE_DIR}"
                OUTPUT_VARIABLE _git_rev
                ERROR_QUIET
                OUTPUT_STRIP_TRAILING_WHITESPACE
                RESULT_VARIABLE _git_rev_rc
            )
            if(_git_rev_rc EQUAL 0)
                set(_rev "${_git_rev}")
            endif()
        endif()
    endif()
endif()

if(NOT _ts MATCHES "^[0-9]+$")
    set(_ts "")
endif()
if(NOT _rev MATCHES "^[0-9A-Za-z._-]+$")
    set(_rev "")
endif()

get_filename_component(_out_dir "${OUTPUT}" DIRECTORY)
file(MAKE_DIRECTORY "${_out_dir}")

set(_tmp "${OUTPUT}.tmp")
file(WRITE "${_tmp}"
"#pragma once\n"
"#define RAVEL_BUILD_TIMESTAMP \"${_ts}\"\n"
"#define RAVEL_BUILD_REV \"${_rev}\"\n"
)

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_tmp}" "${OUTPUT}"
    RESULT_VARIABLE _copy_rc
)
file(REMOVE "${_tmp}")
if(NOT _copy_rc EQUAL 0)
    message(FATAL_ERROR "GenerateBuildStamp.cmake: copy_if_different failed for ${OUTPUT}")
endif()
