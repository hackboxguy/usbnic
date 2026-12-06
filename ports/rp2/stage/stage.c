/* SPDX-License-Identifier: Apache-2.0 */
/* RP2040 boot stage: flash 0x100..0x1000, entered by boot2 like any flash
 * image (boot2 sets VTOR to 0x10000100, loads SP and jumps to the reset
 * vector). It picks a slot (stage_logic.h) and jumps into it. Bare metal:
 * no SDK runtime, no .data/.bss (nothing initialises RAM: the linker script
 * asserts both empty), only the stack.
 *
 * It cannot hang: straight-line code, every loop bounded (two slots, fixed
 * reads), no flash writes, no waiting on hardware. And as a backstop the
 * first thing it does is start the watchdog (~8 s; the firmware's main()
 * then sets its own), so a hang here or before the firmware's main() ends
 * in a reset rather than a dead board. */
#include <stdint.h>

#include "hardware/regs/addressmap.h"
#include "hardware/regs/m0plus.h"
#include "hardware/regs/psm.h"
#include "hardware/regs/watchdog.h"

#include "stage_logic.h"

#ifndef USBNIC_SLOT_A_OFF
#error "USBNIC_SLOT_A_OFF, USBNIC_SLOT_B_OFF, USBNIC_SLOT_SIZE come from ports/rp2/port_post.cmake"
#endif

#define REG(a) (*(volatile uint32_t *)(uintptr_t)(a))

static const uint32_t slot_off[2] = {USBNIC_SLOT_A_OFF, USBNIC_SLOT_B_OFF};

static void watchdog_start(void) {
    REG(WATCHDOG_BASE + WATCHDOG_CTRL_OFFSET) &= ~WATCHDOG_CTRL_ENABLE_BITS;
    /* the tick runs from clk_ref, still the ring oscillator here (nominally
     * 6.5 MHz, so ~1 us); the firmware's clock set-up re-times it. RP2040-E1:
     * the counter goes down by 2 per tick, so the maximum load is ~8.4 s */
    REG(WATCHDOG_BASE + WATCHDOG_TICK_OFFSET) = WATCHDOG_TICK_ENABLE_BITS | 6u;
    /* a watchdog reset resets everything but the oscillators (as the SDK) */
    REG(PSM_BASE + PSM_WDSEL_OFFSET) = PSM_WDSEL_BITS & ~(PSM_WDSEL_ROSC_BITS | PSM_WDSEL_XOSC_BITS);
    REG(WATCHDOG_BASE + WATCHDOG_LOAD_OFFSET) = WATCHDOG_LOAD_BITS;
    REG(WATCHDOG_BASE + WATCHDOG_CTRL_OFFSET) |= WATCHDOG_CTRL_ENABLE_BITS | WATCHDOG_CTRL_PAUSE_DBG0_BITS |
                                                 WATCHDOG_CTRL_PAUSE_DBG1_BITS | WATCHDOG_CTRL_PAUSE_JTAG_BITS;
}

static stage_slot_t read_slot(int i) {
    uint32_t xip = XIP_BASE + slot_off[i];
    const stage_slot_hdr_t *h = (const stage_slot_hdr_t *)(uintptr_t)xip;
    return stage_slot_read(h, REG(xip + STAGE_HDR_SIZE), REG(xip + STAGE_HDR_SIZE + 4), xip, USBNIC_SLOT_SIZE);
}

/* boot ROM function lookup (RP2040 datasheet 2.8.3) */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Warray-bounds"
static void bootloader(void) {
    typedef void *(*lookup_fn)(uint16_t *table, uint32_t code);
    typedef void (*usb_boot_fn)(uint32_t gpio_mask, uint32_t disable_mask);
    lookup_fn lookup = (lookup_fn)(uintptr_t)*(volatile uint16_t *)0x18;
    uint16_t *table = (uint16_t *)(uintptr_t)*(volatile uint16_t *)0x14;
    usb_boot_fn usb_boot = (usb_boot_fn)lookup(table, 'U' | 'B' << 8);
    usb_boot(0, 0);
}
#pragma GCC diagnostic pop

void stage_main(void) __attribute__((noreturn, used));
void stage_main(void) {
    watchdog_start();
    stage_slot_t s[2] = {read_slot(0), read_slot(1)};
    volatile uint32_t *scratch = (volatile uint32_t *)(uintptr_t)(WATCHDOG_BASE + WATCHDOG_SCRATCH0_OFFSET);
    stage_pick_t p = stage_pick(s, scratch[2], scratch[3]);
    scratch[2] = p.scratch2;                /* the request is used up, whatever happens next */
    scratch[3] = p.scratch3;
    if (p.slot < 0) {
        /* nothing bought and nothing asked for: the bootloader drive, as the
         * RP2350 boot ROM does. The firmware's POST /api/bootsel calls the
         * same ROM function with its watchdog running (tested on RP2040). */
        bootloader();
        for (;;) {}                         /* not reached; the watchdog would end it */
    }
    uint32_t vt = XIP_BASE + slot_off[p.slot] + STAGE_HDR_SIZE;
    REG(PPB_BASE + M0PLUS_VTOR_OFFSET) = vt;
    __asm volatile("msr msp, %0\n\tbx %1" : : "r"(REG(vt)), "r"(REG(vt + 4)) : "memory");
    for (;;) {}
}

/* boot2 enters through this table at 0x10000100 */
__attribute__((section(".vectors"), used)) const uint32_t stage_vectors[2] = {
    SRAM_END,
    (uint32_t)(uintptr_t)stage_main,
};
