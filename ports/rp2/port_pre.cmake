# SPDX-License-Identifier: Apache-2.0
#
# rp2 port (RP2040, RP2350), before project(): pico-sdk with the repo's
# pinned TinyUSB and lwIP. PICO_SDK_PATH may override the submodule.
if (NOT PICO_SDK_PATH)
    if (DEFINED ENV{PICO_SDK_PATH})
        set(PICO_SDK_PATH $ENV{PICO_SDK_PATH})
    else ()
        set(PICO_SDK_PATH ${USBNIC_ROOT}/third_party/pico-sdk)
    endif ()
endif ()
if (NOT EXISTS ${PICO_SDK_PATH}/pico_sdk_init.cmake)
    message(FATAL_ERROR "usbnic: pico-sdk not found at ${PICO_SDK_PATH}. "
                        "Run: git submodule update --init")
endif ()
foreach (_f tinyusb/src/tusb.c lwip/src/core/init.c)
    if (NOT EXISTS ${USBNIC_ROOT}/third_party/${_f})
        message(FATAL_ERROR "usbnic: third_party/${_f} missing. Run: git submodule update --init")
    endif ()
endforeach ()

# One TinyUSB and one lwIP for every port (not pico-sdk's nested copies).
set(PICO_TINYUSB_PATH ${USBNIC_ROOT}/third_party/tinyusb CACHE PATH "TinyUSB" FORCE)
set(PICO_LWIP_PATH    ${USBNIC_ROOT}/third_party/lwip    CACHE PATH "lwIP" FORCE)
set(PICO_BOARD ${USBNIC_BOARD_SDK_BOARD} CACHE STRING "pico-sdk board" FORCE)

# RP2350 images are hashed (picotool seal --hash), and picotool only has
# hashing when built with mbedtls, which is pico-sdk's own nested submodule.
set(_mbedtls ${PICO_SDK_PATH}/lib/mbedtls)
if (USBNIC_BOARD_CHIP STREQUAL "rp2350" AND NOT EXISTS ${_mbedtls}/include/mbedtls/sha256.h)
    message(FATAL_ERROR "usbnic: RP2350 images need picotool with hashing, which needs "
                        "${PICO_SDK_PATH}/lib/mbedtls. Run: "
                        "git -C third_party/pico-sdk submodule update --init --depth 1 lib/mbedtls")
endif ()

# Share one picotool build between all build directories. A picotool built
# without mbedtls has no hashing, so a build with it gets its own directory
# (an existing one is found and reused, never rebuilt).
if (NOT PICOTOOL_FETCH_FROM_GIT_PATH AND NOT DEFINED ENV{PICOTOOL_FETCH_FROM_GIT_PATH})
    if (EXISTS ${_mbedtls}/include/mbedtls/sha256.h)
        set(PICOTOOL_FETCH_FROM_GIT_PATH ${USBNIC_ROOT}/build/_picotool-mbedtls)
    else ()
        set(PICOTOOL_FETCH_FROM_GIT_PATH ${USBNIC_ROOT}/build/_picotool)
    endif ()
endif ()

include(${PICO_SDK_PATH}/pico_sdk_init.cmake)
