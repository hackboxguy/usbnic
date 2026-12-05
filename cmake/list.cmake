# SPDX-License-Identifier: Apache-2.0
#
# Print the supported app/board combinations, one "app board" pair per line.
#   cmake [-DAPP=x] [-DBOARD=y] [-DFORMAT=json] -P cmake/list.cmake
# Script mode sets no policies by itself; without this, CMake < 4 rejects
# if(... IN_LIST ...) (CMP0057).
cmake_minimum_required(VERSION 3.13)
get_filename_component(USBNIC_ROOT ${CMAKE_CURRENT_LIST_DIR}/.. ABSOLUTE)
include(${USBNIC_ROOT}/cmake/usbnic.cmake)

# Results go to stdout (message() writes to stderr), so the output can be
# piped and captured; errors still go to stderr with a non-zero exit code.
function(_usbnic_out text)
    execute_process(COMMAND ${CMAKE_COMMAND} -E echo "${text}")
endfunction()

file(GLOB _apps RELATIVE ${USBNIC_ROOT}/apps ${USBNIC_ROOT}/apps/*/app.cmake)
file(GLOB _boards RELATIVE ${USBNIC_ROOT}/boards ${USBNIC_ROOT}/boards/*/board.cmake)
list(TRANSFORM _apps REPLACE "/app.cmake$" "")
list(TRANSFORM _boards REPLACE "/board.cmake$" "")
list(SORT _apps)
list(SORT _boards)

set(_json "")
foreach (a IN LISTS _apps)
    if (APP AND NOT a STREQUAL APP)
        continue()
    endif ()
    foreach (b IN LISTS _boards)
        if (BOARD AND NOT b STREQUAL BOARD)
            continue()
        endif ()
        usbnic_load_board(${b})
        usbnic_load_app(${a})
        usbnic_check_requirements(_ok _why)
        if (_ok)
            if (FORMAT STREQUAL "json")
                if (_json)
                    string(APPEND _json ",")
                endif ()
                string(APPEND _json "{\"app\":\"${a}\",\"board\":\"${b}\"}")
            else ()
                _usbnic_out("${a} ${b}")
            endif ()
        elseif (VERBOSE)
            _usbnic_out("# skip ${a} ${b}: ${_why}")
        endif ()
    endforeach ()
endforeach ()
if (FORMAT STREQUAL "json")
    _usbnic_out("[${_json}]")
endif ()
