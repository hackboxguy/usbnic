# SPDX-License-Identifier: Apache-2.0
#
# usbnic top level: one build = one app for one board.
#   cmake -S . -B build/<app>-<board> -DUSBNIC_APP=<app> -DUSBNIC_BOARD=<board>
# Normally driven by the Makefile (make APP=... BOARD=...).
cmake_minimum_required(VERSION 3.13)

set(USBNIC_ROOT ${CMAKE_CURRENT_LIST_DIR})
include(${USBNIC_ROOT}/cmake/usbnic.cmake)

if (NOT USBNIC_APP OR NOT USBNIC_BOARD)
    message(FATAL_ERROR "usbnic: set USBNIC_APP and USBNIC_BOARD (see 'make list')")
endif ()

usbnic_load_board(${USBNIC_BOARD})
usbnic_load_app(${USBNIC_APP})
usbnic_check_requirements(USBNIC_OK USBNIC_WHY)
if (NOT USBNIC_OK)
    message(FATAL_ERROR "usbnic: app '${USBNIC_APP}' cannot run on board '${USBNIC_BOARD}': ${USBNIC_WHY}")
endif ()

# The port sets up its SDK/toolchain; this must happen before project().
include(${USBNIC_ROOT}/ports/${USBNIC_BOARD_PORT}/port_pre.cmake)

project(usbnic C CXX ASM)
set(CMAKE_C_STANDARD 11)

include(${USBNIC_ROOT}/ports/${USBNIC_BOARD_PORT}/port_post.cmake)
include(${USBNIC_ROOT}/cmake/version.cmake)
include(${USBNIC_ROOT}/ports/${USBNIC_BOARD_PORT}/port.cmake)
include(${USBNIC_ROOT}/core/core.cmake)

add_executable(usbnic)
target_include_directories(usbnic PRIVATE
    ${USBNIC_ROOT}/boards/${USBNIC_BOARD}
    ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_compile_definitions(usbnic PRIVATE
    USBNIC_APP_NAME="${USBNIC_APP}"
    USBNIC_BOARD_NAME="${USBNIC_BOARD}"
    USBNIC_CHIP_NAME="${USBNIC_BOARD_CHIP}")
target_compile_options(usbnic PRIVATE -Wall -Wextra)

usbnic_port_configure(usbnic)    # from ports/<port>/port.cmake
usbnic_core_configure(usbnic)    # from core/core.cmake
usbnic_app_configure(usbnic)     # from apps/<app>/app.cmake
# Experiment builds (make exp): extra compile definitions, marked in the image
# name and written to out/exp/, never to out/. `make` and CI reset both
# variables on every configure, so a cached value cannot leak into them.
set(USBNIC_EXTRA_DEFS "" CACHE STRING "extra compile definitions (experiments only)")
set(USBNIC_EXP_TAG "" CACHE STRING "image name suffix for experiment builds")
set(_usbnic_name "usbnic-${USBNIC_APP}-${USBNIC_BOARD}-${USBNIC_VERSION}")
set(_usbnic_out out)
if (USBNIC_EXTRA_DEFS)
    if (NOT USBNIC_EXP_TAG)
        message(FATAL_ERROR "usbnic: USBNIC_EXTRA_DEFS needs USBNIC_EXP_TAG (image name suffix)")
    endif ()
    target_compile_definitions(usbnic PRIVATE ${USBNIC_EXTRA_DEFS})
    set(_usbnic_name "${_usbnic_name}-${USBNIC_EXP_TAG}")
    set(_usbnic_out out/exp)
    message(STATUS "usbnic: EXPERIMENT build '${USBNIC_EXP_TAG}': ${USBNIC_EXTRA_DEFS}")
elseif (USBNIC_EXP_TAG)
    message(FATAL_ERROR "usbnic: USBNIC_EXP_TAG without USBNIC_EXTRA_DEFS")
endif ()
usbnic_port_finalize(usbnic "${_usbnic_name}" ${_usbnic_out})

message(STATUS "usbnic: app=${USBNIC_APP} board=${USBNIC_BOARD} "
               "port=${USBNIC_BOARD_PORT} chip=${USBNIC_BOARD_CHIP} version=${USBNIC_VERSION}")
