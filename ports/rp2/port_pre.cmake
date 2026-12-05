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

# Share one picotool build between all build directories.
if (NOT PICOTOOL_FETCH_FROM_GIT_PATH AND NOT DEFINED ENV{PICOTOOL_FETCH_FROM_GIT_PATH})
    set(PICOTOOL_FETCH_FROM_GIT_PATH ${USBNIC_ROOT}/build/_picotool)
endif ()

include(${PICO_SDK_PATH}/pico_sdk_init.cmake)
