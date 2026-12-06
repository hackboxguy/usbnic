# SPDX-License-Identifier: Apache-2.0
#
# rp2 port sources: WS2812 status LED (PIO) and pico-sdk libraries.
function(usbnic_port_configure target)
    target_sources(${target} PRIVATE ${USBNIC_ROOT}/ports/rp2/led.c ${USBNIC_ROOT}/ports/rp2/port.c)
    target_include_directories(${target} PRIVATE ${USBNIC_ROOT}/ports/rp2)
    pico_generate_pio_header(${target} ${USBNIC_ROOT}/ports/rp2/ws2812.pio)
    target_link_libraries(${target} PRIVATE
        pico_stdlib pico_unique_id pico_rand hardware_pio hardware_dma hardware_watchdog hardware_flash hardware_timer
        tinyusb_device pico_lwip_nosys)
    if (SPI IN_LIST USBNIC_APP_PORT_FEATURES)
        target_sources(${target} PRIVATE ${USBNIC_ROOT}/ports/rp2/port_spi.c)
        target_link_libraries(${target} PRIVATE hardware_spi)
    endif ()
    if (CORE1 IN_LIST USBNIC_APP_PORT_FEATURES)
        target_sources(${target} PRIVATE ${USBNIC_ROOT}/ports/rp2/port_core1.c)
        target_link_libraries(${target} PRIVATE pico_multicore)
    endif ()
    if (USBNIC_EXTRA_DEFS MATCHES "USBNIC_EXP_POWERLOG")
        target_link_libraries(${target} PRIVATE hardware_adc)     # experiment only
    endif ()
    pico_enable_stdio_usb(${target} 0)
    pico_enable_stdio_uart(${target} 1)   # as the prototype (UART log is off by default)
endfunction()
