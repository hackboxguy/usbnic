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
    # the layout matches port.c's table (static asserts there):
    #   RP2040: [image | image2 | 64 KB job store | 64 KB recorder], slots 64 KB aligned
    #   RP2350: [8 KB partition table | A | B | job store | recorder], slots 4 KB aligned
    if (_chip STREQUAL "rp2350")
        set(_boot_kb 8)
        math(EXPR _img_kb "((${USBNIC_BOARD_FLASH_KB} - 128 - ${_boot_kb}) / 2) / 4 * 4")
        # A/B images for the boot ROM (phase 6): every image is "try before you
        # buy" (a FLASH_UPDATE boot runs it on trial until the firmware buys it)
        # and hashed (the ROM checks the whole image at every boot). The install
        # UF2 below clears the TBYB bit, as the ROM does at the buy.
        target_compile_definitions(${target} PRIVATE PICO_CRT0_IMAGE_TYPE_TBYB=1)
        pico_hash_binary(${target})
    else ()
        set(_boot_kb 0)
        math(EXPR _img_kb "((${USBNIC_BOARD_FLASH_KB} - 128) / 2) / 64 * 64")
    endif ()
    target_compile_definitions(${target} PRIVATE USBNIC_BOOT_KB=${_boot_kb})
    pico_add_extra_outputs(${target})
    # budget (cmake/check_budget.cmake): the image must fit one slot
    math(EXPR _ram_kb "${USBNIC_CORE_RAM_KB} + ${USBNIC_APP_RAM_KB}")
    get_filename_component(_tc_dir ${CMAKE_C_COMPILER} DIRECTORY)
    find_program(USBNIC_SIZE arm-none-eabi-size HINTS ${_tc_dir} REQUIRED)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -DSIZE=${USBNIC_SIZE} -DELF=$<TARGET_FILE:${target}>
                -DRAM_KB=${_ram_kb} -DIMAGE_KB=${_img_kb} -DNAME=${USBNIC_APP}/${USBNIC_BOARD}
                -P ${USBNIC_ROOT}/cmake/check_budget.cmake
        VERBATIM)
    target_compile_definitions(${target} PRIVATE USBNIC_IMAGE_KB=${_img_kb})
    # out/ (out/exp/ for experiments) gets the UF2 under its final name
    if (_chip STREQUAL "rp2350")
        # The install UF2 (tools/fwtool.py): partition table + the image in
        # slot A, its TBYB bit cleared + slot B's first sector blanked, all
        # "absolute" blocks. From any state of the board it ends in the A/B
        # layout running this image from A. The SDK's UF2 (slot-targeted,
        # TBYB) stays in the build directory.
        math(EXPR _flash_b "${USBNIC_BOARD_FLASH_KB} * 1024")
        math(EXPR _a_off "${_boot_kb} * 1024")
        math(EXPR _b_off "(${_boot_kb} + ${_img_kb}) * 1024")
        math(EXPR _rec_off "(${USBNIC_BOARD_FLASH_KB} - 128) * 1024")   # port.c: layout.fwrec, 8 KB
        set(_ptjson ${CMAKE_CURRENT_BINARY_DIR}/${target}_pt.json)
        configure_file(${USBNIC_ROOT}/ports/rp2/partition_table.json.in ${_ptjson} @ONLY)
        find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
        set(_dir $<TARGET_FILE_DIR:${target}>)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND picotool partition create ${_ptjson} ${_dir}/${output_name}_pt.uf2
            COMMAND ${Python3_EXECUTABLE} -I ${USBNIC_ROOT}/tools/fwtool.py install
                    --image ${_dir}/${output_name}.uf2 --table ${_dir}/${output_name}_pt.uf2
                    --slot-a ${_a_off} --slot-b ${_b_off} --slot-size ${_img_kb}K --flash-size ${_flash_b}
                    --records ${_rec_off},8192 --out ${_dir}/${output_name}-install.uf2
            # the .fw update file for the web UI (System page): the SDK's
            # slot-targeted image (TBYB) with a header naming chip, board, app,
            # version and layout (core/app/fw_header.h)
            COMMAND ${Python3_EXECUTABLE} -I ${USBNIC_ROOT}/tools/fwtool.py fw
                    --image ${_dir}/${output_name}.uf2 --chip ${USBNIC_BOARD_CHIP} --board ${USBNIC_BOARD}
                    --app ${USBNIC_APP} --version ${USBNIC_VERSION} --date ${USBNIC_SOURCE_DATE}
                    --boot-kb ${_boot_kb} --slot-kb ${_img_kb} --out ${_dir}/${output_name}.fw
            COMMAND ${CMAKE_COMMAND} -E make_directory ${USBNIC_ROOT}/${out_dir}
            COMMAND ${CMAKE_COMMAND} -E copy ${_dir}/${output_name}-install.uf2
                    ${USBNIC_ROOT}/${out_dir}/${output_name}.uf2
            COMMAND ${CMAKE_COMMAND} -E copy ${_dir}/${output_name}.fw ${USBNIC_ROOT}/${out_dir}/${output_name}.fw
            COMMENT "usbnic: ${out_dir}/${output_name}.uf2 (install UF2: partition table + slot A), .fw (update)"
            VERBATIM)
    else ()
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory ${USBNIC_ROOT}/${out_dir}
            COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE_DIR:${target}>/${output_name}.uf2 ${USBNIC_ROOT}/${out_dir}/
            COMMENT "usbnic: ${out_dir}/${output_name}.uf2")
    endif ()
endfunction()
