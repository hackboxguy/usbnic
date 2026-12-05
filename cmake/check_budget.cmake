# SPDX-License-Identifier: Apache-2.0
#
# Link-time budget (plan section 3), run after every link:
#   cmake -DSIZE=<arm-none-eabi-size> -DELF=<file> -DRAM_KB=<n> -DIMAGE_KB=<n>
#         -DNAME=<label> -P check_budget.cmake
# RAM_KB:   static RAM (.data + .bss) allowed: the core budget plus the app's
#           (USBNIC_CORE_RAM_KB + USBNIC_APP_RAM_KB). The C heap (malloc) and
#           the stack come on top; /api/info heap_arena shows the C heap peak.
# IMAGE_KB: the port's image slot (flash layout table): the image must fit,
#           so a second image (phase 6) always has the same room.
cmake_minimum_required(VERSION 3.13)
execute_process(COMMAND ${SIZE} -B ${ELF} OUTPUT_VARIABLE _out RESULT_VARIABLE _r)
if (NOT _r EQUAL 0)
    message(FATAL_ERROR "usbnic budget: ${SIZE} failed on ${ELF}")
endif ()
string(REGEX MATCH "\n *([0-9]+)[ \t]+([0-9]+)[ \t]+([0-9]+)" _m "${_out}")
set(_text ${CMAKE_MATCH_1})
set(_data ${CMAKE_MATCH_2})
set(_bss ${CMAKE_MATCH_3})
math(EXPR _ram "${_data} + ${_bss}")
math(EXPR _flash "${_text} + ${_data}")
math(EXPR _ram_max "${RAM_KB} * 1024")
math(EXPR _img_max "${IMAGE_KB} * 1024")
math(EXPR _ram_pct "${_ram} * 100 / ${_ram_max}")
math(EXPR _img_pct "${_flash} * 100 / ${_img_max}")
message("usbnic budget ${NAME}: static RAM ${_ram} of ${_ram_max} B (${_ram_pct} %), "
        "image ${_flash} of ${_img_max} B (${_img_pct} %)")
if (_ram GREATER _ram_max)
    message(FATAL_ERROR "usbnic budget ${NAME}: static RAM ${_ram} B exceeds ${RAM_KB} KB "
                        "(USBNIC_CORE_RAM_KB + USBNIC_APP_RAM_KB)")
endif ()
if (_flash GREATER _img_max)
    message(FATAL_ERROR "usbnic budget ${NAME}: image ${_flash} B exceeds the ${IMAGE_KB} KB image slot")
endif ()
