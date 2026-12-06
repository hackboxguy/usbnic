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

# One image (RP2350: the boot ROM maps either slot to 0x10000000), or one
# per slot (RP2040: no address translation, so every app is linked at slot A
# and at slot B; the boot stage at flash 0 picks one). CMakeLists.txt builds
# every target named here from the same sources.
if (_chip STREQUAL "rp2350")
    set(USBNIC_PORT_IMAGES usbnic)
else ()
    set(USBNIC_PORT_IMAGES usbnic usbnic_b)
endif ()

# The layout matches port.c's table (static asserts there):
#   [boot | slot A | slot B | update record 8 KB | jobstore 56 KB | recorder 64 KB]
#   boot: RP2350 8 KB partition table; RP2040 4 KB boot2 + boot stage.
#   Slots 4 KB aligned: 1980 KB each on 4 MB, 956 KB each on 2 MB.
if (_chip STREQUAL "rp2350")
    set(_boot_kb 8)
else ()
    set(_boot_kb 4)
endif ()
math(EXPR _img_kb "((${USBNIC_BOARD_FLASH_KB} - 128 - ${_boot_kb}) / 2) / 4 * 4")
math(EXPR _flash_b "${USBNIC_BOARD_FLASH_KB} * 1024")
math(EXPR _a_off "${_boot_kb} * 1024")
math(EXPR _b_off "(${_boot_kb} + ${_img_kb}) * 1024")
math(EXPR _slot_b "${_img_kb} * 1024")
math(EXPR _rec_off "(${USBNIC_BOARD_FLASH_KB} - 128) * 1024")   # port.c: layout.fwrec, 8 KB
find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)

function(_usbnic_image_common target)
    target_compile_definitions(${target} PRIVATE
        USBNIC_PORT_RP2=1
        PICO_RP2040_USB_FAST_IRQ=1    # USB IRQ path in RAM (plan §1, lesson 8)
        # program name, version and date come from port.c (usbnic_version.h);
        # the SDK's own would use the target name and __DATE__ (not reproducible)
        PICO_NO_BI_PROGRAM_NAME=1
        PICO_NO_BI_PROGRAM_BUILD_DATE=1
        USBNIC_BOOT_KB=${_boot_kb}
        USBNIC_IMAGE_KB=${_img_kb})
    pico_add_extra_outputs(${target})
    # budget (tools/budget.py, core/core.cmake): static RAM split into core
    # and app, a total per chip; the image must fit one slot
    if (USBNIC_BOARD_CHIP STREQUAL "rp2040")
        math(EXPR _ram_kb "${USBNIC_CORE_RAM_KB} + ${USBNIC_APP_RAM_KB}")
        set(_ram_why "core + app")
    else ()
        math(EXPR _ram_kb "${USBNIC_BOARD_RAM_KB} - ${USBNIC_RAM_RESERVE_KB}")
        set(_ram_why "${USBNIC_BOARD_RAM_KB} KB less ${USBNIC_RAM_RESERVE_KB} KB for heap and stacks")
    endif ()
    set(_also)                          # the port parts the app asked for count as the app's
    if (SPI IN_LIST USBNIC_APP_PORT_FEATURES)
        list(APPEND _also --also /ports/rp2/port_spi.c --also /hardware_spi/)
    endif ()
    if (CORE1 IN_LIST USBNIC_APP_PORT_FEATURES)
        list(APPEND _also --also /ports/rp2/port_core1.c --also /pico_multicore/)   # incl. its 2 KB stack
    endif ()
    get_filename_component(_tc_dir ${CMAKE_C_COMPILER} DIRECTORY)
    find_program(USBNIC_SIZE arm-none-eabi-size HINTS ${_tc_dir} REQUIRED)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${Python3_EXECUTABLE} -I ${USBNIC_ROOT}/tools/budget.py --size ${USBNIC_SIZE}
                --elf $<TARGET_FILE:${target}> --map $<TARGET_FILE:${target}>.map --app ${USBNIC_APP}
                --core-kb ${USBNIC_CORE_RAM_KB} --app-kb ${USBNIC_APP_RAM_KB} --total-kb ${_ram_kb}
                --total-why ${_ram_why} --image-kb ${_img_kb} --name ${USBNIC_APP}/${USBNIC_BOARD} ${_also}
        VERBATIM)
endfunction()

function(usbnic_port_finalize targets output_name out_dir)
    if (_chip STREQUAL "rp2350")
        set(target usbnic)
        set_target_properties(${target} PROPERTIES OUTPUT_NAME ${output_name})
        # A/B images for the boot ROM (phase 6): every image is "try before you
        # buy" (a FLASH_UPDATE boot runs it on trial until the firmware buys it)
        # and hashed (the ROM checks the whole image at every boot). The install
        # UF2 below clears the TBYB bit, as the ROM does at the buy. (picotool
        # steps before pico_add_extra_outputs, in _usbnic_image_common.)
        target_compile_definitions(${target} PRIVATE PICO_CRT0_IMAGE_TYPE_TBYB=1)
        pico_hash_binary(${target})
        _usbnic_image_common(${target})
        # The install UF2 (tools/fwtool.py): partition table + the image in
        # slot A, its TBYB bit cleared + slot B's first sector blanked, all
        # "absolute" blocks. From any state of the board it ends in the A/B
        # layout running this image from A. The SDK's UF2 (slot-targeted,
        # TBYB) stays in the build directory.
        set(_ptjson ${CMAKE_CURRENT_BINARY_DIR}/${target}_pt.json)
        configure_file(${USBNIC_ROOT}/ports/rp2/partition_table.json.in ${_ptjson} @ONLY)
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
        return()
    endif ()

    # ---- RP2040: boot stage + two slot links (ports/rp2/stage/stage_logic.h)
    set(_slot_off ${_a_off} ${_b_off})
    set(_slot_tag a b)
    foreach (i 0 1)
        list(GET targets ${i} target)
        list(GET _slot_off ${i} off)
        list(GET _slot_tag ${i} tag)
        set_target_properties(${target} PROPERTIES OUTPUT_NAME ${output_name}-slot${tag})
        _usbnic_image_common(${target})
        target_sources(${target} PRIVATE ${USBNIC_ROOT}/ports/rp2/slot_hdr.c)
        # linked at the slot: the SDK's flash region and boot2 section replaced
        set(_ld ${CMAKE_CURRENT_BINARY_DIR}/ld_${target})
        math(EXPR _org "0x10000000 + ${off}" OUTPUT_FORMAT HEXADECIMAL)
        file(WRITE ${_ld}/pico_flash_region.ld "FLASH(rx) : ORIGIN = ${_org}, LENGTH = ${_slot_b}\n")
        configure_file(${USBNIC_ROOT}/ports/rp2/ld/section_boot2.incl ${_ld}/section_boot2.incl COPYONLY)
        pico_add_linker_script_override_path(${target} ${_ld})
        set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${_ld}/section_boot2.incl ${_ld}/pico_flash_region.ld)
    endforeach ()

    # the stage: bare metal, boot2 in front (ports/rp2/stage/stage.ld)
    add_executable(usbnic_stage ${USBNIC_ROOT}/ports/rp2/stage/stage.c)
    target_include_directories(usbnic_stage PRIVATE ${USBNIC_ROOT}/ports/rp2/stage)
    target_compile_definitions(usbnic_stage PRIVATE
        USBNIC_SLOT_A_OFF=${_a_off} USBNIC_SLOT_B_OFF=${_b_off} USBNIC_SLOT_SIZE=${_slot_b})
    target_compile_options(usbnic_stage PRIVATE -Wall -Wextra -Werror -Os -ffreestanding)
    # boot2's object once (linking bs2_default_library would add it twice: 512 bytes)
    target_sources(usbnic_stage PRIVATE $<TARGET_OBJECTS:bs2_default_library>)
    target_link_libraries(usbnic_stage PRIVATE hardware_regs)
    target_link_options(usbnic_stage PRIVATE -nostartfiles LINKER:--script=${USBNIC_ROOT}/ports/rp2/stage/stage.ld)
    set_target_properties(usbnic_stage PROPERTIES LINK_DEPENDS ${USBNIC_ROOT}/ports/rp2/stage/stage.ld)
    add_custom_command(TARGET usbnic_stage POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:usbnic_stage> ${CMAKE_CURRENT_BINARY_DIR}/usbnic_stage.bin
        VERBATIM)

    # install UF2 (stage + slot A, bought; B and the update record blank) and .fw (both links)
    list(GET targets 0 _ta)
    list(GET targets 1 _tb)
    add_dependencies(${_ta} usbnic_stage ${_tb})
    set(_dir $<TARGET_FILE_DIR:${_ta}>)
    add_custom_command(TARGET ${_ta} POST_BUILD
        COMMAND ${Python3_EXECUTABLE} -I ${USBNIC_ROOT}/tools/fwtool.py install2040
                --stage ${CMAKE_CURRENT_BINARY_DIR}/usbnic_stage.bin --image ${_dir}/${output_name}-slota.bin
                --slot-a ${_a_off} --slot-b ${_b_off} --slot-size ${_img_kb}K --flash-size ${_flash_b}
                --records ${_rec_off},8192 --out ${_dir}/${output_name}-install.uf2
        COMMAND ${Python3_EXECUTABLE} -I ${USBNIC_ROOT}/tools/fwtool.py fw
                --image-a ${_dir}/${output_name}-slota.bin --image-b $<TARGET_FILE_DIR:${_tb}>/${output_name}-slotb.bin
                --slot-a ${_a_off} --slot-b ${_b_off}
                --chip ${USBNIC_BOARD_CHIP} --board ${USBNIC_BOARD}
                --app ${USBNIC_APP} --version ${USBNIC_VERSION} --date ${USBNIC_SOURCE_DATE}
                --boot-kb ${_boot_kb} --slot-kb ${_img_kb} --out ${_dir}/${output_name}.fw
        COMMAND ${CMAKE_COMMAND} -E make_directory ${USBNIC_ROOT}/${out_dir}
        COMMAND ${CMAKE_COMMAND} -E copy ${_dir}/${output_name}-install.uf2 ${USBNIC_ROOT}/${out_dir}/${output_name}.uf2
        COMMAND ${CMAKE_COMMAND} -E copy ${_dir}/${output_name}.fw ${USBNIC_ROOT}/${out_dir}/${output_name}.fw
        COMMENT "usbnic: ${out_dir}/${output_name}.uf2 (install UF2: boot stage + slot A), .fw (update)"
        VERBATIM)
endfunction()
