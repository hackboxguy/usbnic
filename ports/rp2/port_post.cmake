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
        PICO_RP2040_USB_FAST_IRQ=1    # USB IRQ path in RAM (plan §1, lesson 8)
        # program name, version and date come from port.c (usbnic_version.h);
        # the SDK's own would use the target name and __DATE__ (not reproducible)
        PICO_NO_BI_PROGRAM_NAME=1
        PICO_NO_BI_PROGRAM_BUILD_DATE=1)
    set_target_properties(${target} PROPERTIES OUTPUT_NAME ${output_name})
    pico_add_extra_outputs(${target})
    # budget (cmake/check_budget.cmake); the image slot matches port.c's
    # layout table: (flash - 64 KB job store - 64 KB recorder) / 2, 64 KB aligned
    math(EXPR _img_kb "((${USBNIC_BOARD_FLASH_KB} - 128) / 2) / 64 * 64")
    math(EXPR _ram_kb "${USBNIC_CORE_RAM_KB} + ${USBNIC_APP_RAM_KB}")
    get_filename_component(_tc_dir ${CMAKE_C_COMPILER} DIRECTORY)
    find_program(USBNIC_SIZE arm-none-eabi-size HINTS ${_tc_dir} REQUIRED)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -DSIZE=${USBNIC_SIZE} -DELF=$<TARGET_FILE:${target}>
                -DRAM_KB=${_ram_kb} -DIMAGE_KB=${_img_kb} -DNAME=${USBNIC_APP}/${USBNIC_BOARD}
                -P ${USBNIC_ROOT}/cmake/check_budget.cmake
        VERBATIM)
    target_compile_definitions(${target} PRIVATE USBNIC_IMAGE_KB=${_img_kb})
    # copy the UF2 to out/ (out/exp/ for experiments) under its final name
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${USBNIC_ROOT}/${out_dir}
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE_DIR:${target}>/${output_name}.uf2 ${USBNIC_ROOT}/${out_dir}/
        COMMENT "usbnic: ${out_dir}/${output_name}.uf2")
endfunction()
