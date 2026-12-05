/* SPDX-License-Identifier: Apache-2.0 */
/* rp2 port (RP2040, RP2350) on pico-sdk: usbnic/port.h. */
#include "usbnic/port.h"

#include <stdio.h>
#include <string.h>

#include "hardware/flash.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "pico/binary_info.h"
#include "pico/bootrom.h"
#include "pico/rand.h"
#include "pico/stdlib.h"
#include "pico/unique_id.h"

#include "usbnic_version.h"

/* Identity in the image, for `picotool info -a <file.uf2>` (plan 7.1): the
 * core's "usbnic-id:" string (core/main.c) carries the same for any port. */
bi_decl(bi_program_name("usbnic-" USBNIC_APP_NAME))
bi_decl(bi_program_version_string(USBNIC_VERSION))
bi_decl(bi_program_build_date_string(USBNIC_SOURCE_DATE))
bi_decl(bi_program_build_attribute("app=" USBNIC_APP_NAME))
bi_decl(bi_program_build_attribute("board=" USBNIC_BOARD_NAME))
bi_decl(bi_program_build_attribute("chip=" USBNIC_CHIP_NAME))

void port_init(void) {
#if PROBE_UART_LOG
    stdio_uart_init();      /* UART0 on GP0 (TX) / GP1 (RX), 115200 8N1 */
#endif
}

uint32_t port_time_us(void) { return time_us_32(); }
uint64_t port_time_us64(void) { return time_us_64(); }
uint32_t port_time_ms(void) { return to_ms_since_boot(get_absolute_time()); }

void port_unique_id(uint8_t id[8]) {
    pico_unique_board_id_t u;
    pico_get_unique_board_id(&u);
    memcpy(id, u.id, 8);
}

uint32_t port_random32(void) { return get_rand_32(); }

void port_watchdog_start(uint32_t timeout_ms) { watchdog_enable(timeout_ms, true); }
void port_watchdog_feed(void) { watchdog_update(); }
const char *port_reset_reason(void) {
    return watchdog_enable_caused_reboot() ? "watchdog" : "power-on/run";
}

void port_reboot_to_bootloader(void) {
    reset_usb_boot(0, 0);
    for (;;) {}
}

uint32_t port_irq_save(void) { return save_and_disable_interrupts(); }
void port_irq_restore(uint32_t s) { restore_interrupts(s); }
bool port_in_interrupt(void) { return __get_current_exception() != 0; }

void port_console_write(const char *s, size_t len) {
#if PROBE_UART_LOG
    fwrite(s, 1, len, stdout);   /* blocks ~7 ms per line at 115200: off by default */
#else
    (void)s; (void)len;
#endif
}

/* ---- flash layout ----
 *   [image | image2 | jobstore 64 KB | recorder 4 x 16 KB]
 * image and image2 split the rest evenly (64 KB aligned): 960 KB each on
 * 2 MB flash, 1984 KB each on 4 MB. The recorder stays where phase 1 put it
 * (the last 64 KB), so slots written by older firmware remain readable. */
#define KB            1024u
#define RECORDER_SIZE (4 * 16 * KB)
#define JOBSTORE_SIZE (64 * KB)
#define IMAGE_SIZE    ((((PICO_FLASH_SIZE_BYTES - RECORDER_SIZE - JOBSTORE_SIZE) / 2) / (64 * KB)) * (64 * KB))

static const port_flash_layout_t layout = {
    .flash_size = PICO_FLASH_SIZE_BYTES,
    .erase_size = FLASH_SECTOR_SIZE,
    .write_size = FLASH_PAGE_SIZE,
    .image      = {0, IMAGE_SIZE},
    .image2     = {IMAGE_SIZE, IMAGE_SIZE},
    .jobstore   = {PICO_FLASH_SIZE_BYTES - RECORDER_SIZE - JOBSTORE_SIZE, JOBSTORE_SIZE},
    .recorder   = {PICO_FLASH_SIZE_BYTES - RECORDER_SIZE, RECORDER_SIZE},
};
_Static_assert(2 * IMAGE_SIZE + JOBSTORE_SIZE + RECORDER_SIZE <= PICO_FLASH_SIZE_BYTES, "flash layout");
_Static_assert(IMAGE_SIZE == USBNIC_IMAGE_KB * KB, "image slot differs from the budget in port_post.cmake");

const port_flash_layout_t *port_flash_layout(void) { return &layout; }

/* ---- recorder slots: 4 x 16 KB, memory-mapped for reading (XIP) ---- */
#define SLOT_COUNT 4u
#define SLOT_SIZE  (16 * KB)

unsigned port_slot_count(void) { return SLOT_COUNT; }
uint32_t port_slot_size(void) { return SLOT_SIZE; }

static uint32_t slot_off(unsigned slot) { return layout.recorder.offset + slot * SLOT_SIZE; }

bool port_slot_erase(unsigned slot) {
    if (slot >= SLOT_COUNT) return false;
    /* one 4 KB sector at a time (~50 ms each, interrupts off, USB NAKs),
     * with interrupts back on in between so USB and timers catch up */
    for (uint32_t o = 0; o < SLOT_SIZE; o += FLASH_SECTOR_SIZE) {
        uint32_t irq = save_and_disable_interrupts();
        flash_range_erase(slot_off(slot) + o, FLASH_SECTOR_SIZE);
        restore_interrupts(irq);
    }
    return true;
}

bool port_slot_write(unsigned slot, uint32_t off, const void *data, size_t len) {
    if (slot >= SLOT_COUNT || off % FLASH_PAGE_SIZE || len % FLASH_PAGE_SIZE || off + len > SLOT_SIZE)
        return false;
    uint32_t irq = save_and_disable_interrupts();
    flash_range_program(slot_off(slot) + off, data, len);
    restore_interrupts(irq);
    return true;
}

bool port_slot_read(unsigned slot, uint32_t off, void *buf, size_t len) {
    if (slot >= SLOT_COUNT || off > SLOT_SIZE || len > SLOT_SIZE - off) return false;
    memcpy(buf, (const uint8_t *)(XIP_BASE + slot_off(slot) + off), len);
    return true;
}
