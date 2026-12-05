# SPDX-License-Identifier: Apache-2.0
#
# rp2 port, after project().
pico_sdk_init()

if (PICO_PLATFORM MATCHES "^rp2350")
    set(_chip rp2350)
else ()
    set(_chip rp2040)
endif ()
if (NOT _chip STREQUAL USBNIC_BOARD_CHIP)
    message(FATAL_ERROR "usbnic: board ${USBNIC_BOARD} says chip ${USBNIC_BOARD_CHIP}, "
                        "but pico-sdk board ${PICO_BOARD} is ${PICO_PLATFORM}")
endif ()

function(usbnic_port_finalize target output_name out_dir)
    target_compile_definitions(${target} PRIVATE
        USBNIC_PORT_RP2=1
        PICO_RP2040_USB_FAST_IRQ=1)   # USB IRQ path in RAM (plan §1, lesson 8)
    set_target_properties(${target} PROPERTIES OUTPUT_NAME ${output_name})
    pico_add_extra_outputs(${target})
    # copy the UF2 to out/ (out/exp/ for experiments) under its final name
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${USBNIC_ROOT}/${out_dir}
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE_DIR:${target}>/${output_name}.uf2 ${USBNIC_ROOT}/${out_dir}/
        COMMENT "usbnic: ${out_dir}/${output_name}.uf2")
endfunction()
