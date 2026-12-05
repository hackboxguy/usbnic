# SPDX-License-Identifier: Apache-2.0
#
# Reproducible version stamp (no build date/time):
#   USBNIC_VERSION      git describe --tags, or 0.0.0-g<hash> before the first tag;
#                       "-dirty" when the tree has uncommitted changes
#   USBNIC_GIT_HASH     short commit hash
#   USBNIC_SOURCE_EPOCH $SOURCE_DATE_EPOCH, else the commit time
# Written to <build>/generated/usbnic_version.h.
find_package(Git QUIET)
set(USBNIC_GIT_HASH "unknown")
set(USBNIC_VERSION "0.0.0-unknown")
set(USBNIC_SOURCE_EPOCH 0)
if (GIT_FOUND AND EXISTS ${USBNIC_ROOT}/.git)
    execute_process(COMMAND ${GIT_EXECUTABLE} rev-parse --short=8 HEAD
                    WORKING_DIRECTORY ${USBNIC_ROOT} OUTPUT_VARIABLE _h
                    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _r)
    if (_r EQUAL 0)
        set(USBNIC_GIT_HASH ${_h})
    endif ()
    execute_process(COMMAND ${GIT_EXECUTABLE} describe --tags --dirty --match "v[0-9]*"
                    WORKING_DIRECTORY ${USBNIC_ROOT} OUTPUT_VARIABLE _d
                    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _r)
    if (_r EQUAL 0)
        string(REGEX REPLACE "^v" "" USBNIC_VERSION ${_d})
    else ()
        # refresh first: the SDK's picotool fetch touches CMakeLists.txt, and an
        # unrefreshed index would report that timestamp change as "dirty"
        execute_process(COMMAND ${GIT_EXECUTABLE} update-index -q --refresh
                        WORKING_DIRECTORY ${USBNIC_ROOT} OUTPUT_QUIET ERROR_QUIET)
        execute_process(COMMAND ${GIT_EXECUTABLE} diff-index --quiet HEAD --
                        WORKING_DIRECTORY ${USBNIC_ROOT} RESULT_VARIABLE _dirty ERROR_QUIET)
        set(USBNIC_VERSION "0.0.0-g${USBNIC_GIT_HASH}")
        if (NOT _dirty EQUAL 0)
            string(APPEND USBNIC_VERSION "-dirty")
        endif ()
    endif ()
    execute_process(COMMAND ${GIT_EXECUTABLE} log -1 --format=%ct
                    WORKING_DIRECTORY ${USBNIC_ROOT} OUTPUT_VARIABLE _t
                    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _r)
    if (_r EQUAL 0)
        set(USBNIC_SOURCE_EPOCH ${_t})
    endif ()
endif ()
if (DEFINED ENV{SOURCE_DATE_EPOCH})
    set(USBNIC_SOURCE_EPOCH $ENV{SOURCE_DATE_EPOCH})
endif ()
# ISO date of the source epoch (string(TIMESTAMP) honours SOURCE_DATE_EPOCH)
set(_saved_sde "$ENV{SOURCE_DATE_EPOCH}")
set(ENV{SOURCE_DATE_EPOCH} ${USBNIC_SOURCE_EPOCH})
string(TIMESTAMP USBNIC_SOURCE_DATE "%Y-%m-%dT%H:%M:%SZ" UTC)
set(ENV{SOURCE_DATE_EPOCH} "${_saved_sde}")
configure_file(${USBNIC_ROOT}/cmake/usbnic_version.h.in
               ${CMAKE_CURRENT_BINARY_DIR}/generated/usbnic_version.h @ONLY)
