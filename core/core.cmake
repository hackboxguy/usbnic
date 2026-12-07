# SPDX-License-Identifier: Apache-2.0
#
# The shared USB-network core: CDC-NCM (patched driver), netif glue, DHCP,
# own-name DNS, mDNS, diagnostics, HTTP and the app API. Chip-specific calls
# go through the port API (core/include/usbnic/port.h, ports/<port>/).
set(USBNIC_CORE_DIR ${CMAKE_CURRENT_LIST_DIR})
# Static RAM budgets (.data + .bss, RAM functions included), checked after
# every link by tools/budget.py, which splits the image's static RAM by the
# link map into the app's part (objects under apps/<app>/) and the rest:
#   USBNIC_CORE_RAM_KB  the core with the SDK, TinyUSB and lwIP; the same on
#                       every chip. Plan section 3 aims at 64 KB for 128 KB
#                       parts; measured ~78 KB (architecture.md, memory table).
#   USBNIC_APP_RAM_KB   the app's own part (app.cmake, default 8).
#   total per chip      RP2040: core + app, as before. Larger chips: the
#                       chip's RAM less USBNIC_RAM_RESERVE_KB for the C heap
#                       (12 KB peak in hosttest) and the stacks.
set(USBNIC_CORE_RAM_KB 80)
set(USBNIC_RAM_RESERVE_KB 128)
set(USBNIC_TINYUSB_NET ${USBNIC_ROOT}/third_party/tinyusb/lib/networking)

function(usbnic_core_configure target)
    target_sources(${target} PRIVATE
        ${USBNIC_CORE_DIR}/main.c
        ${USBNIC_CORE_DIR}/usb/usb_descriptors.c
        ${USBNIC_CORE_DIR}/usb/ncm_device.c
        ${USBNIC_CORE_DIR}/usb/ntb_validate.c
        ${USBNIC_CORE_DIR}/usb/ncm_function.c
        ${USBNIC_CORE_DIR}/usb/usb_layout.c
        ${USBNIC_CORE_DIR}/net/net_glue.c
        ${USBNIC_CORE_DIR}/net/net_services.c
        ${USBNIC_CORE_DIR}/net/dns_own.c
        ${USBNIC_CORE_DIR}/net/dns_parse.c
        ${USBNIC_CORE_DIR}/net/rx_hold.c
        ${USBNIC_CORE_DIR}/net/tcp_guard.c
        ${USBNIC_CORE_DIR}/net/tcp_service.c
        ${USBNIC_CORE_DIR}/http/http_guard.c
        ${USBNIC_CORE_DIR}/http/http_parse.c
        ${USBNIC_CORE_DIR}/http/http_resp.c
        ${USBNIC_CORE_DIR}/http/http_server.c
        ${USBNIC_CORE_DIR}/http/json.c
        ${USBNIC_CORE_DIR}/ws/ws_frame.c
        ${USBNIC_CORE_DIR}/ws/ws_handshake.c
        ${USBNIC_CORE_DIR}/ws/ws_server.c
        ${USBNIC_CORE_DIR}/app/core_api.c
        ${USBNIC_CORE_DIR}/app/action.c
        ${USBNIC_CORE_DIR}/app/app_glue.c
        ${USBNIC_CORE_DIR}/app/fwupdate.c
        ${USBNIC_CORE_DIR}/app/fw_header.c
        ${USBNIC_CORE_DIR}/app/sha256.c
        ${USBNIC_CORE_DIR}/diag/stats.c
        ${USBNIC_CORE_DIR}/diag/logring.c
        ${USBNIC_CORE_DIR}/diag/usbtrace.c
        ${USBNIC_CORE_DIR}/diag/blackbox.c
        ${USBNIC_CORE_DIR}/diag/quiet_gate.c
        ${USBNIC_CORE_DIR}/diag/busy_log.c
        ${USBNIC_CORE_DIR}/diag/exp_split.c
        ${USBNIC_TINYUSB_NET}/dhserver.c)
    # the core's web files: page shell, shared styles, /system (served before the app's)
    usbnic_embed_files(${target} usbnic_core_files
        ${USBNIC_CORE_DIR}/ui/usbnic.css ${USBNIC_CORE_DIR}/ui/usbnic.js ${USBNIC_CORE_DIR}/ui/usbnic-ws.js
        ${USBNIC_CORE_DIR}/ui/system.html ${USBNIC_CORE_DIR}/ui/system.js ${USBNIC_CORE_DIR}/ui/favicon.svg)
    target_include_directories(${target} PRIVATE
        ${USBNIC_CORE_DIR}/include
        ${USBNIC_CORE_DIR}
        ${USBNIC_CORE_DIR}/app
        ${USBNIC_CORE_DIR}/usb
        ${USBNIC_CORE_DIR}/net
        ${USBNIC_CORE_DIR}/http
        ${USBNIC_CORE_DIR}/diag
        ${USBNIC_CORE_DIR}/ws
        ${USBNIC_TINYUSB_NET})
    # the handshake (SHA-1) runs once per connection: small beats fast
    # (sha1_block is 1.3 KB at -O3, 0.3 KB at -Os)
    set_source_files_properties(${USBNIC_CORE_DIR}/ws/ws_handshake.c PROPERTIES COMPILE_OPTIONS -Os)
    # USB trace: wrap the TinyUSB DCD entry points (no SDK changes)
    target_link_options(${target} PRIVATE
        -Wl,--wrap=dcd_event_handler -Wl,--wrap=dcd_edpt_stall)
endfunction()
