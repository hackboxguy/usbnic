# SPDX-License-Identifier: Apache-2.0
#
# wsled: WS2812 LED control from the page (the first real app, plan phase 2).
# Pixel 0 is the board's onboard WS2812; boards that define
# USBNIC_WSLED_STRIP_PIN in board.h also drive an external strip there.
set(USBNIC_APP_REQUIRES   WS2812)
set(USBNIC_APP_MIN_RAM_KB 128)

function(usbnic_app_configure target)
    target_sources(${target} PRIVATE ${USBNIC_APP_DIR}/wsled.c)
    target_include_directories(${target} PRIVATE ${USBNIC_APP_DIR})
    usbnic_app_www(${target} wsled_files ${USBNIC_APP_DIR}/www index.html app.js)
    target_link_libraries(${target} PRIVATE pico_lwip_mdns)
endfunction()
