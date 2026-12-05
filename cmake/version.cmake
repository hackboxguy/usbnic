# SPDX-License-Identifier: Apache-2.0
#
# Reproducible version stamp (no build date/time):
#   USBNIC_VERSION      git describe --tags, or 0.0.0-g<hash> before the first tag;
#                       "-dirty" when the tree has uncommitted changes
#   USBNIC_GIT_HASH     short commit hash
#   USBNIC_SOURCE_EPOCH $SOURCE_DATE_EPOCH, else the commit time
# Without git metadata (a source archive):
#   - VERSION at the top level, filled in by `git archive` (export-subst in
#     .gitattributes; GitHub's source downloads do the same): line 1 the tag
#     description (empty before the first tag), line 2 the short hash, line 3
#     the commit time;
#   - or -DUSBNIC_VERSION_OVERRIDE=1.2.3 (wins over everything; with it,
#     set SOURCE_DATE_EPOCH for the date).
# A build that ends up with neither says "0.0.0-unknown" and date 1970: never
# release such an image.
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
if (USBNIC_GIT_HASH STREQUAL "unknown" AND EXISTS ${USBNIC_ROOT}/VERSION)
    file(STRINGS ${USBNIC_ROOT}/VERSION _v)
    list(LENGTH _v _n)
    if (_n GREATER_EQUAL 3)
        list(GET _v 0 _desc)
        list(GET _v 1 _hash)
        list(GET _v 2 _time)
        if (NOT _hash MATCHES "Format:" AND _hash MATCHES "^[0-9a-f]+$")
            set(USBNIC_GIT_HASH ${_hash})
            if (_desc MATCHES "^v[0-9]")
                string(REGEX REPLACE "^v" "" USBNIC_VERSION ${_desc})
            else ()
                set(USBNIC_VERSION "0.0.0-g${_hash}")
            endif ()
            if (_time MATCHES "^[0-9]+$")
                set(USBNIC_SOURCE_EPOCH ${_time})
            endif ()
        endif ()
    endif ()
endif ()
set(USBNIC_VERSION_OVERRIDE "" CACHE STRING "firmware version for builds without git metadata")
if (USBNIC_VERSION_OVERRIDE)
    set(USBNIC_VERSION ${USBNIC_VERSION_OVERRIDE})
endif ()
if (USBNIC_VERSION STREQUAL "0.0.0-unknown")
    message(WARNING "usbnic: no version (no git metadata, no filled-in VERSION, no "
                    "USBNIC_VERSION_OVERRIDE): the image says 0.0.0-unknown, built 1970")
endif ()
if (DEFINED ENV{SOURCE_DATE_EPOCH})
    set(USBNIC_SOURCE_EPOCH $ENV{SOURCE_DATE_EPOCH})
endif ()
# ISO date of the source epoch (string(TIMESTAMP) honours SOURCE_DATE_EPOCH)
set(_saved_sde "$ENV{SOURCE_DATE_EPOCH}")
set(ENV{SOURCE_DATE_EPOCH} ${USBNIC_SOURCE_EPOCH})
string(TIMESTAMP USBNIC_SOURCE_DATE "%Y-%m-%dT%H:%M:%SZ" UTC)
set(ENV{SOURCE_DATE_EPOCH} "${_saved_sde}")
# bcdDevice: major.minor of the version as BCD (0.0.x -> 0x0000, 1.2.x -> 0x0102)
set(USBNIC_BCD_DEVICE 0x0000)
if (USBNIC_VERSION MATCHES "^([0-9]+)\\.([0-9]+)")
    if (CMAKE_MATCH_1 LESS 100 AND CMAKE_MATCH_2 LESS 100)
        math(EXPR _maj_t "${CMAKE_MATCH_1} / 10")
        math(EXPR _maj_o "${CMAKE_MATCH_1} % 10")
        math(EXPR _min_t "${CMAKE_MATCH_2} / 10")
        math(EXPR _min_o "${CMAKE_MATCH_2} % 10")
        set(USBNIC_BCD_DEVICE "0x${_maj_t}${_maj_o}${_min_t}${_min_o}")
    endif ()
endif ()
configure_file(${USBNIC_ROOT}/cmake/usbnic_version.h.in
               ${CMAKE_CURRENT_BINARY_DIR}/generated/usbnic_version.h @ONLY)
