# SPDX-License-Identifier: Apache-2.0
#
# can: a CAN interface for the attached PC (slcan over TCP port 3333, the
# page for the bus state). Needs an MCP2515-compatible controller on SPI
# (capability MCP2515, USBNIC_CAN_* pins in board.h) and a second core.
# Two 256-frame rings between the cores (~12 KB of static RAM) and the view's
# batch (1.4 KB, WebSocket channel can.frames).
set(USBNIC_APP_REQUIRES   SPI MCP2515)
set(USBNIC_APP_RAM_KB     20)
set(USBNIC_APP_PORT_FEATURES SPI CORE1)

function(usbnic_app_configure target)
    target_sources(${target} PRIVATE ${USBNIC_APP_DIR}/can.c ${USBNIC_APP_DIR}/can_timing.c
                   ${USBNIC_APP_DIR}/slcan.c ${USBNIC_APP_DIR}/mcp2515.c
                   ${USBNIC_APP_DIR}/can_view.c)
    target_include_directories(${target} PRIVATE ${USBNIC_APP_DIR})
    usbnic_app_www(${target} can_files ${USBNIC_APP_DIR}/www index.html app.js app.css canview.js)
    target_link_libraries(${target} PRIVATE pico_lwip_mdns)
endfunction()
