# SPDX-License-Identifier: Apache-2.0
#
# probe: USB-NIC diagnostics app (reference + regression test).
# Phase 0: placeholder that proves the toolchain and the pinned
# pico-sdk/TinyUSB/lwIP compile together. Phase 1 migrates the prototype.
set(USBNIC_APP_REQUIRES   WS2812)
set(USBNIC_APP_MIN_RAM_KB 128)

function(usbnic_app_configure target)
    target_sources(${target} PRIVATE ${USBNIC_APP_DIR}/phase0_main.c)
    target_include_directories(${target} PRIVATE ${USBNIC_APP_DIR})
    target_link_libraries(${target} PRIVATE
        pico_stdlib pico_unique_id tinyusb_device pico_lwip_nosys)
    pico_enable_stdio_usb(${target} 0)
    pico_enable_stdio_uart(${target} 0)
endfunction()
