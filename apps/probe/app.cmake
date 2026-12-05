# SPDX-License-Identifier: Apache-2.0
#
# probe: USB-NIC diagnostics app (reference + regression test).
# Identity (USB IDs, strings, hostname): app_config.h.
set(USBNIC_APP_REQUIRES   WS2812)
set(USBNIC_APP_MIN_RAM_KB 128)

function(usbnic_app_configure target)
    target_sources(${target} PRIVATE ${USBNIC_APP_DIR}/http_api.c)
    target_include_directories(${target} PRIVATE ${USBNIC_APP_DIR})

    pico_add_library(usbnic_probe_www NOFLAG)
    pico_set_lwip_httpd_content(usbnic_probe_www INTERFACE
        ${USBNIC_APP_DIR}/www/index.shtml
        ${USBNIC_APP_DIR}/www/app.js
        ${USBNIC_APP_DIR}/www/style.css)
    target_link_libraries(${target} PRIVATE
        pico_lwip_http pico_lwip_mdns usbnic_probe_www)
endfunction()
