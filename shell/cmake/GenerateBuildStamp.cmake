# Generates RavelBuildStamp.h at build time, updating it only when the stamp changes
# so only BuildInfo.cpp recompiles when HEAD advances.

if(NOT DEFINED OUTPUT OR OUTPUT STREQUAL "")
    message(FATAL_ERROR "GenerateBuildStamp.cmake: OUTPUT is required")
endif()
if(NOT DEFINED SOURCE_DIR OR SOURCE_DIR STREQUAL "")
    message(FATAL_ERROR "GenerateBuildStamp.cmake: SOURCE_DIR is required")
endif()

set(_ver "")
if(DEFINED OVERRIDE_VERSION)
    string(STRIP "${OVERRIDE_VERSION}" _ver)
endif()

set(_base_ver "")
if(DEFINED BASE_VERSION)
    string(STRIP "${BASE_VERSION}" _base_ver)
endif()

set(_channel "")
if(DEFINED CHANNEL)
    string(STRIP "${CHANNEL}" _channel)
endif()

set(_ts "")
if(DEFINED OVERRIDE_TIMESTAMP)
    string(STRIP "${OVERRIDE_TIMESTAMP}" _ts)
endif()

set(_rev "")
if(DEFINED OVERRIDE_REV)
    string(STRIP "${OVERRIDE_REV}" _rev)
endif()

find_program(GIT_EXECUTABLE git)
if(_ts STREQUAL "" OR _rev STREQUAL "")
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

if(_ver STREQUAL "" AND NOT _base_ver STREQUAL "")
    set(_repo_root "${SOURCE_DIR}/..")
    set(_counter_file "${_repo_root}/changes/nightly.json")
    if(EXISTS "${_counter_file}")
        file(READ "${_counter_file}" _counter_json)
        string(JSON _nightly_num ERROR_VARIABLE _nightly_err GET "${_counter_json}" number)
        if(NOT _nightly_err AND _nightly_num MATCHES "^[1-9][0-9]*$")
            set(_nightly_base "${_base_ver}-nightly.${_nightly_num}")
            set(_is_clean_nightly FALSE)
            if(_channel STREQUAL "Nightly" AND GIT_EXECUTABLE)
                execute_process(
                    COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
                    WORKING_DIRECTORY "${_repo_root}"
                    OUTPUT_VARIABLE _git_head
                    ERROR_QUIET
                    OUTPUT_STRIP_TRAILING_WHITESPACE
                    RESULT_VARIABLE _git_head_rc
                )
                execute_process(
                    COMMAND "${GIT_EXECUTABLE}" status --porcelain
                    WORKING_DIRECTORY "${_repo_root}"
                    OUTPUT_VARIABLE _git_status
                    ERROR_QUIET
                    OUTPUT_STRIP_TRAILING_WHITESPACE
                    RESULT_VARIABLE _git_status_rc
                )
                execute_process(
                    COMMAND "${GIT_EXECUTABLE}" log -1 --format=%H -- changes/nightly.json
                    WORKING_DIRECTORY "${_repo_root}"
                    OUTPUT_VARIABLE _counter_commit
                    ERROR_QUIET
                    OUTPUT_STRIP_TRAILING_WHITESPACE
                    RESULT_VARIABLE _counter_commit_rc
                )
                set(_unreleased_dir "${_repo_root}/changes/unreleased")
                set(_has_unreleased FALSE)
                if(IS_DIRECTORY "${_unreleased_dir}")
                    file(GLOB _unreleased_entries RELATIVE "${_unreleased_dir}" "${_unreleased_dir}/*.md")
                    foreach(_entry IN LISTS _unreleased_entries)
                        if(NOT _entry STREQUAL "README.md" AND NOT _entry MATCHES "^\\.")
                            if(NOT IS_DIRECTORY "${_unreleased_dir}/${_entry}")
                                set(_has_unreleased TRUE)
                            endif()
                        endif()
                    endforeach()
                else()
                    set(_has_unreleased TRUE)
                endif()
                set(_changelog_file "${_repo_root}/CHANGELOG.md")
                set(_header_matches FALSE)
                if(EXISTS "${_changelog_file}")
                    file(STRINGS "${_changelog_file}" _header_lines REGEX "^## ")
                    if(_header_lines)
                        list(GET _header_lines 0 _first_header)
                        string(FIND "${_first_header}" "## ${_nightly_base} · " _hdr_pos)
                        if(_hdr_pos EQUAL 0)
                            set(_header_matches TRUE)
                        endif()
                    endif()
                endif()
                if(_git_head_rc EQUAL 0 AND NOT _git_head STREQUAL ""
                   AND _git_status_rc EQUAL 0 AND _git_status STREQUAL ""
                   AND _counter_commit_rc EQUAL 0 AND _counter_commit STREQUAL _git_head
                   AND NOT _has_unreleased
                   AND _header_matches)
                    set(_is_clean_nightly TRUE)
                endif()
            endif()
            if(_is_clean_nightly)
                set(_ver "${_nightly_base}")
            else()
                set(_ver "${_nightly_base}+dev")
            endif()
        endif()
    endif()
endif()

if(NOT _ver MATCHES "^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)(-[0-9A-Za-z-]+(\\.[0-9A-Za-z-]+)*)?(\\+[0-9A-Za-z-]+(\\.[0-9A-Za-z-]+)*)?$")
    set(_ver "")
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
"#define RAVEL_BUILD_VERSION \"${_ver}\"\n"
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
