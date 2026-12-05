# SPDX-License-Identifier: Apache-2.0
#
# Native (host-compiled) unit tests for pure-logic core code.
# Phase 0: harness + self-test. Phase 1 adds the DNS parser, HTTP header
# lookup, Host/Origin/token verdict and NTB validation (plan section 8).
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
