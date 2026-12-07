# SPDX-License-Identifier: Apache-2.0
#
# probe: USB-NIC diagnostics app (reference + regression test).
# Identity (USB IDs, strings, hostname): app_config.h.
set(USBNIC_APP_REQUIRES   )               # any board: the core drives either LED kind
set(USBNIC_APP_MIN_RAM_KB 128)

function(usbnic_app_configure target)
    target_sources(${target} PRIVATE ${USBNIC_APP_DIR}/probe.c)
    target_include_directories(${target} PRIVATE ${USBNIC_APP_DIR})

    usbnic_app_www(${target} probe_files ${USBNIC_APP_DIR}/www index.html app.js)
    target_link_libraries(${target} PRIVATE pico_lwip_mdns)
endfunction()
