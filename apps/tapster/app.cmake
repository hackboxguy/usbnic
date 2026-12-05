# SPDX-License-Identifier: Apache-2.0
#
# tapster: touch-tip driver from the tapster project (plan section 8, phase
# 2b). Composite device: the network function plus tapster's vendor HID
# interface (layout ncm+tapster-hid). Needs a board with the tapster pin map
# (capability TAPSTER, USBNIC_TAPSTER_* in board.h).
set(USBNIC_APP_REQUIRES   TAPSTER)

function(usbnic_app_configure target)
    target_sources(${target} PRIVATE ${USBNIC_APP_DIR}/tapster.c ${USBNIC_APP_DIR}/tapster_core.c)
    target_include_directories(${target} PRIVATE ${USBNIC_APP_DIR})
    target_compile_definitions(${target} PRIVATE TAPSTER_USBNIC=1)
    usbnic_app_www(${target} tapster_files ${USBNIC_APP_DIR}/www index.html app.js)
    target_link_libraries(${target} PRIVATE pico_lwip_mdns)
endfunction()
