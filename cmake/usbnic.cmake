# SPDX-License-Identifier: Apache-2.0
#
# Board/app descriptions and requirement matching. Usable from a normal
# configure run and from script mode (cmake -P cmake/list.cmake).
#
# boards/<name>/board.cmake sets:
#   USBNIC_BOARD_PORT      port directory under ports/ (e.g. rp2)
#   USBNIC_BOARD_CHIP      chip name (rp2040, rp2350, ...)
#   USBNIC_BOARD_SDK_BOARD SDK board name (e.g. PICO_BOARD for rp2)
#   USBNIC_BOARD_RAM_KB    total RAM
#   USBNIC_BOARD_FLASH_KB  flash size
#   USBNIC_BOARD_CAPS      list of capabilities (PIO, WS2812, I2C, SPI, CAN, ...)
#
# apps/<name>/app.cmake sets:
#   USBNIC_APP_REQUIRES    list of capabilities the app needs
#   USBNIC_APP_MIN_RAM_KB  minimum board RAM
#   USBNIC_APP_PORT_FEATURES  optional port parts the app uses: SPI (port_spi_*),
#                          CORE1 (port_core1_*); others are not linked (the rp2
#                          second core's stack alone is 2 KB of RAM)
#   USBNIC_APP_RAM_KB      the app's own static RAM budget (default 8; tools/budget.py
#                          checks the app's objects against it), added to
#                          the core's for the link-time check
# and defines function(usbnic_app_configure target).

macro(usbnic_load_board name)
    if (NOT EXISTS ${USBNIC_ROOT}/boards/${name}/board.cmake)
        message(FATAL_ERROR "usbnic: unknown board '${name}' (no boards/${name}/board.cmake)")
    endif ()
    foreach (v PORT CHIP SDK_BOARD RAM_KB FLASH_KB CAPS)
        unset(USBNIC_BOARD_${v})
    endforeach ()
    include(${USBNIC_ROOT}/boards/${name}/board.cmake)
endmacro()

macro(usbnic_load_app name)
    if (NOT EXISTS ${USBNIC_ROOT}/apps/${name}/app.cmake)
        message(FATAL_ERROR "usbnic: unknown app '${name}' (no apps/${name}/app.cmake)")
    endif ()
    unset(USBNIC_APP_REQUIRES)
    unset(USBNIC_APP_MIN_RAM_KB)
    unset(USBNIC_APP_PORT_FEATURES)
    set(USBNIC_APP_RAM_KB 8)
    set(USBNIC_APP_DIR ${USBNIC_ROOT}/apps/${name})
    include(${USBNIC_ROOT}/apps/${name}/app.cmake)
endmacro()

# result_var: TRUE/FALSE, why_var: reason when FALSE
function(usbnic_check_requirements result_var why_var)
    foreach (cap IN LISTS USBNIC_APP_REQUIRES)
        if (NOT cap IN_LIST USBNIC_BOARD_CAPS)
            set(${result_var} FALSE PARENT_SCOPE)
            set(${why_var} "board lacks capability ${cap}" PARENT_SCOPE)
            return()
        endif ()
    endforeach ()
    if (USBNIC_APP_MIN_RAM_KB AND USBNIC_BOARD_RAM_KB LESS USBNIC_APP_MIN_RAM_KB)
        set(${result_var} FALSE PARENT_SCOPE)
        set(${why_var} "needs ${USBNIC_APP_MIN_RAM_KB} KB RAM, board has ${USBNIC_BOARD_RAM_KB} KB" PARENT_SCOPE)
        return()
    endif ()
    set(${result_var} TRUE PARENT_SCOPE)
    set(${why_var} "" PARENT_SCOPE)
endfunction()

# Static web files of an app, compiled into the image (cmake/embed_files.cmake).
#   usbnic_embed_files(<target> <symbol> /abs/file1 /abs/file2 ...)
# Served at /<basename>; a later file replaces an earlier one of the same name.
function(usbnic_embed_files target symbol)
    set(out ${CMAKE_CURRENT_BINARY_DIR}/generated/${target}_${symbol}.c)   # per image (RP2040: two links)
    string(REPLACE ";" "\;" files_arg "${ARGN}")
    add_custom_command(OUTPUT ${out}
        COMMAND ${CMAKE_COMMAND} -DOUT=${out} -DSYMBOL=${symbol}
                "-DFILES=${files_arg}" -P ${USBNIC_ROOT}/cmake/embed_files.cmake
        DEPENDS ${ARGN} ${USBNIC_ROOT}/cmake/embed_files.cmake
        COMMENT "usbnic: embedding ${symbol}")
    target_sources(${target} PRIVATE ${out})
endfunction()

# An app's own web files (index.html, app.js, ...). The core serves the shell
# (/usbnic.css, /usbnic.js, /favicon.svg) and /system itself; an app file of
# the same name is never served.
#   usbnic_app_www(<target> <symbol> <dir> file1 file2 ...)
function(usbnic_app_www target symbol dir)
    set(files "")
    foreach (f IN LISTS ARGN)
        list(APPEND files ${dir}/${f})
    endforeach ()
    usbnic_embed_files(${target} ${symbol} ${files})
endfunction()
