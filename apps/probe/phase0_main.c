/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Phase 0 placeholder for the probe app. It exists only so that CI and
 * `make all` build a real image against the pinned pico-sdk, TinyUSB and
 * lwIP. It has no USB device function: if it is ever flashed, it starts
 * lwIP once and drops straight back into the USB bootloader, so the board
 * is never left without a way to reflash it.
 */
#include "lwip/init.h"
#include "pico/bootrom.h"
#include "pico/stdlib.h"
#include "tusb.h"
#include "board.h"
#include "usbnic_version.h"

/* Referenced so the strings land in the image (visible with `strings`). */
const char usbnic_phase0_id[] =
    "usbnic " USBNIC_APP_NAME " " USBNIC_BOARD_NAME " " USBNIC_VERSION " (phase 0 placeholder)";

int main(void) {
    lwip_init();
    (void)tud_inited();
    __asm volatile("" ::"r"(usbnic_phase0_id));
    sleep_ms(100);
    reset_usb_boot(0, 0);
    for (;;) tight_loop_contents();
}
