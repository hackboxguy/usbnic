# SPDX-License-Identifier: Apache-2.0
#
# Native (host-compiled) unit tests for pure-logic core code.
# Each test compiles the same source file as the firmware (no copies).
cmake_minimum_required(VERSION 3.13)
project(usbnic_unittest C)
set(CMAKE_C_STANDARD 11)
enable_testing()

add_compile_options(-Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-omit-frame-pointer)
add_link_options(-fsanitize=address,undefined)

function(usbnic_unittest name)
    add_executable(${name} ${ARGN})
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME ${name} COMMAND ${name})
endfunction()

usbnic_unittest(test_harness test_harness.c)

set(CORE ${CMAKE_CURRENT_SOURCE_DIR}/../../core)
set(TUSB ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/tinyusb/src)

usbnic_unittest(test_dns test_dns.c ${CORE}/net/dns_parse.c)
target_include_directories(test_dns PRIVATE ${CORE}/net)

usbnic_unittest(test_http_guard test_http_guard.c ${CORE}/http/http_guard.c)
target_include_directories(test_http_guard PRIVATE ${CORE}/http)

set(CANAPP ${CMAKE_CURRENT_SOURCE_DIR}/../../apps/can)
usbnic_unittest(test_can_timing test_can_timing.c ${CANAPP}/can_timing.c)
target_include_directories(test_can_timing PRIVATE ${CANAPP})
usbnic_unittest(test_slcan test_slcan.c ${CANAPP}/slcan.c)
target_include_directories(test_slcan PRIVATE ${CANAPP})
usbnic_unittest(test_can_ring test_can_ring.c)
target_include_directories(test_can_ring PRIVATE ${CANAPP})
find_package(Threads REQUIRED)
target_link_libraries(test_can_ring PRIVATE Threads::Threads)
usbnic_unittest(test_mcp2515 test_mcp2515.c fake_mcp2515.c ${CANAPP}/mcp2515.c ${CANAPP}/can_timing.c)
target_include_directories(test_mcp2515 PRIVATE ${CANAPP})
usbnic_unittest(test_can_view test_can_view.c ${CANAPP}/can_view.c)
target_include_directories(test_can_view PRIVATE ${CANAPP})

usbnic_unittest(test_quiet_gate test_quiet_gate.c ${CORE}/diag/quiet_gate.c)
target_include_directories(test_quiet_gate PRIVATE ${CORE}/diag)
usbnic_unittest(test_busy_log test_busy_log.c ${CORE}/diag/busy_log.c)
target_include_directories(test_busy_log PRIVATE ${CORE}/diag)

usbnic_unittest(test_tcp_guard test_tcp_guard.c ${CORE}/net/tcp_guard.c)
target_include_directories(test_tcp_guard PRIVATE ${CORE}/net)

usbnic_unittest(test_ntb test_ntb.c ${CORE}/usb/ntb_validate.c)
# stub first: its tusb_config.h must win over the firmware one in core/usb
target_include_directories(test_ntb BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/stub)
target_include_directories(test_ntb PRIVATE ${CORE}/usb ${TUSB})

usbnic_unittest(test_http_parse test_http_parse.c ${CORE}/http/http_parse.c ${CORE}/http/http_guard.c)
target_include_directories(test_http_parse PRIVATE ${CORE}/http)

# WebSocket (core/ws): frame parser and builder; handshake checks, SHA-1, base64
usbnic_unittest(test_ws_frame test_ws_frame.c ${CORE}/ws/ws_frame.c)
target_include_directories(test_ws_frame PRIVATE ${CORE}/ws)
usbnic_unittest(test_ws_handshake test_ws_handshake.c ${CORE}/ws/ws_handshake.c ${CORE}/http/http_guard.c)
target_include_directories(test_ws_handshake PRIVATE ${CORE}/ws ${CORE}/http)

usbnic_unittest(test_json test_json.c ${CORE}/http/json.c)
usbnic_unittest(test_http_resp test_http_resp.c ${CORE}/http/http_resp.c)
target_include_directories(test_http_resp PRIVATE ${CORE}/http)
target_include_directories(test_json PRIVATE ${CORE}/include)

usbnic_unittest(test_usb_layout test_usb_layout.c ${CORE}/usb/usb_layout.c ${CORE}/usb/ncm_function.c)
target_include_directories(test_usb_layout BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/stub)
target_include_directories(test_usb_layout PRIVATE ${CORE}/usb ${CORE}/include ${TUSB})

# RP2040 boot stage: slot checks and the stage's choice (ports/rp2/stage/stage_logic.h)
usbnic_unittest(test_stage test_stage.c)
target_include_directories(test_stage PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../ports/rp2/stage)

# tapster core (apps/tapster), with the tapster project's fake HAL and clicker model
set(TAPSTER ${CMAKE_CURRENT_SOURCE_DIR}/../../apps/tapster)
usbnic_unittest(test_tapster_core test_tapster_core.c ${TAPSTER}/tapster_core.c ${CORE}/diag/quiet_gate.c)
target_include_directories(test_tapster_core PRIVATE ${TAPSTER} ${CORE}/diag)
add_test(NAME test_tapster_core_disarm COMMAND test_tapster_core disarm)
add_test(NAME test_tapster_core_quiet_fresh COMMAND test_tapster_core fresh)

# host test tools: static checks (shadowed helpers, pyflakes if installed)
find_program(PYTHON3 python3)
if(NOT PYTHON3)
    message(FATAL_ERROR "python3 is needed for the hosttest lint")
endif()
set(HOSTTEST ${CMAKE_CURRENT_SOURCE_DIR}/../hosttest)
add_test(NAME hosttest_lint_selftest COMMAND ${PYTHON3} -I ${HOSTTEST}/lint.py --selftest)
add_test(NAME hosttest_lint COMMAND ${PYTHON3} -I ${HOSTTEST}/lint.py ${HOSTTEST}/hosttest.py ${HOSTTEST}/lint.py
         ${HOSTTEST}/wsclient.py)

# firmware files (install UF2, later the .fw update file): build-time tool
set(FWTOOL ${CMAKE_CURRENT_SOURCE_DIR}/../fwtool.py)
add_test(NAME fwtool_selftest COMMAND ${PYTHON3} -I ${FWTOOL} --selftest)
file(GLOB PAGES ${CMAKE_CURRENT_SOURCE_DIR}/../../apps/*/www/*.html ${CMAKE_CURRENT_SOURCE_DIR}/../../core/ui/*.html)
add_test(NAME page_lint COMMAND ${PYTHON3} -I ${CMAKE_CURRENT_SOURCE_DIR}/page_lint.py ${PAGES})
# the page's stream (core/ui/usbnic-ws.js): reconnect rules with fakes; node, no packages
# (preinstalled on the CI runner; skipped where there is no node)
find_program(NODE node)
if (NODE)
    add_test(NAME usbnic_ws_js COMMAND ${NODE} ${CMAKE_CURRENT_SOURCE_DIR}/test_usbnic_ws.js
             ${CMAKE_CURRENT_SOURCE_DIR}/../../core/ui/usbnic-ws.js)
    # the can page's view logic: decode, per-ID table, trace, filter
    add_test(NAME can_page_js COMMAND ${NODE} ${CMAKE_CURRENT_SOURCE_DIR}/test_can_page.js
             ${CMAKE_CURRENT_SOURCE_DIR}/../../apps/can/www/canview.js)
else ()
    message(STATUS "node not found: tests usbnic_ws_js and can_page_js skipped")
endif ()
add_test(NAME budget_selftest COMMAND ${PYTHON3} -I ${CMAKE_CURRENT_SOURCE_DIR}/../budget.py --selftest)
add_test(NAME fwtool_lint COMMAND ${PYTHON3} -I ${HOSTTEST}/lint.py ${FWTOOL} ${CMAKE_CURRENT_SOURCE_DIR}/../fwupdate.py
         ${CMAKE_CURRENT_SOURCE_DIR}/../powercut.py ${CMAKE_CURRENT_SOURCE_DIR}/../budget.py
         ${CMAKE_CURRENT_SOURCE_DIR}/page_lint.py)

# .fw header (core/app): SHA-256 vectors, and a file written by fwtool, so the
# C reader and the Python writer agree on the format
add_executable(test_fw_header test_fw_header.c ${CORE}/app/fw_header.c ${CORE}/app/sha256.c)
target_include_directories(test_fw_header PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CORE}/app)
add_test(NAME fwtool_testfw COMMAND ${PYTHON3} -I ${FWTOOL} testfw ${CMAKE_CURRENT_BINARY_DIR}/test.fw)
set_tests_properties(fwtool_testfw PROPERTIES FIXTURES_SETUP testfw)
add_test(NAME test_fw_header COMMAND test_fw_header ${CMAKE_CURRENT_BINARY_DIR}/test.fw)
set_tests_properties(test_fw_header PROPERTIES FIXTURES_REQUIRED testfw)

# core/net/rx_hold.c with lwIP's own pbuf and pool code (the firmware's lwipopts.h)
set(LWIPSRC ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/lwip/src)
set(LWIP_HOST ${LWIPSRC}/core/pbuf.c ${LWIPSRC}/core/memp.c ${LWIPSRC}/core/mem.c
    ${LWIPSRC}/core/def.c ${LWIPSRC}/core/stats.c)
set_source_files_properties(${LWIP_HOST} PROPERTIES COMPILE_OPTIONS "-w")
usbnic_unittest(test_rx_hold test_rx_hold.c ${CORE}/net/rx_hold.c ${LWIP_HOST})
target_include_directories(test_rx_hold BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/stub_lwip)
target_include_directories(test_rx_hold PRIVATE ${CORE}/net ${LWIPSRC}/include)
