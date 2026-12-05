/* SPDX-License-Identifier: Apache-2.0 */
#include "blackbox.h"

#include <stdio.h>
#include <string.h>

#include "hardware/flash.h"
#include "hardware/sync.h"
#include "pico/stdlib.h"
#include "tusb.h"

#include "logring.h"
#include "stats.h"
#include "core_api.h"
#include "usbtrace.h"

#define BB_SLOTS      4
#define BB_SLOT_SIZE  (16 * 1024)
#define BB_OFFSET     (PICO_FLASH_SIZE_BYTES - BB_SLOTS * BB_SLOT_SIZE)
#define BB_MAGIC      0x58425250u          /* "PRBX" */
#define BB_MAX_WRITES 24                   /* per boot, bounds flash wear */

typedef struct {
    uint32_t magic, session, uptime_ms, len;
} bb_hdr_t;

uint32_t g_bb_session, g_bb_writes;
static unsigned my_slot;
static uint32_t next_at_ms;                /* 0 = nothing scheduled */
static bool was_mounted;
static uint32_t mount_ms;
static uint8_t plan_idx;
static uint32_t last_snap_ms;
static unsigned long last_snap_total;
static uint8_t buf[BB_SLOT_SIZE] __attribute__((aligned(4)));

static const bb_hdr_t *slot_hdr(unsigned s) {
    return (const bb_hdr_t *)(XIP_BASE + BB_OFFSET + s * BB_SLOT_SIZE);
}

void blackbox_init(void) {
    uint32_t max = 0;
    for (unsigned s = 0; s < BB_SLOTS; s++) {
        const bb_hdr_t *h = slot_hdr(s);
        if (h->magic == BB_MAGIC && h->session > max && h->session != 0xFFFFFFFFu) max = h->session;
    }
    g_bb_session = max + 1;
    my_slot = g_bb_session % BB_SLOTS;
}

static void snapshot(void) {
    bb_hdr_t h = {BB_MAGIC, g_bb_session, to_ms_since_boot(get_absolute_time()), 0};
    size_t room = BB_SLOT_SIZE - sizeof h;
    h.len = (uint32_t)logring_copy((char *)buf + sizeof h, room);
    memcpy(buf, &h, sizeof h);
    last_snap_total = logring_total();
    last_snap_ms = h.uptime_ms;
    size_t prog = (sizeof h + h.len + FLASH_PAGE_SIZE - 1) & ~(size_t)(FLASH_PAGE_SIZE - 1);
    if (prog > BB_SLOT_SIZE) prog = BB_SLOT_SIZE;
    memset(buf + sizeof h + h.len, 0xFF, prog - sizeof h - h.len);

    uint32_t off = BB_OFFSET + my_slot * BB_SLOT_SIZE;
    uint32_t irq = save_and_disable_interrupts();    /* ~100 ms; USB NAKs meanwhile */
    flash_range_erase(off, BB_SLOT_SIZE);
    flash_range_program(off, buf, prog);
    restore_interrupts(irq);
    g_bb_writes++;
}

void blackbox_trigger(uint32_t delay_ms) {
    uint32_t at = to_ms_since_boot(get_absolute_time()) + delay_ms;
    if (next_at_ms == 0 || at < next_at_ms) next_at_ms = at ? at : 1;
}

/* After mount: snapshots at +3, +8, +20, +60 s (Windows starts the function
 * driver within the first seconds). Stalls/suspend trigger extra ones. */
static const uint32_t plan_ms[] = {3000, 8000, 20000, 60000};

/* After the plan: snapshot again when the log has grown, at most every
 * 15 s for the first 16 writes, then every 60 s, so the 24-write cap covers
 * several minutes of a session (e.g. a phone that loads the page only after
 * Wi-Fi is switched off, minutes after plug-in). Deferred while HTTP data
 * is moving: a write stops the USB IRQ for 100-250 ms. */
#define BB_CHANGED_FAST_MS   15000
#define BB_CHANGED_SLOW_MS   60000
#define BB_FAST_WRITES       16

void blackbox_task(void) {
    uint32_t now = to_ms_since_boot(get_absolute_time());
    bool m = tud_mounted();
    if (m && !was_mounted) { mount_ms = now; plan_idx = 0; }
    was_mounted = m;
    if (m && plan_idx < sizeof plan_ms / sizeof plan_ms[0] && now - mount_ms >= plan_ms[plan_idx]) {
        plan_idx++;
        blackbox_trigger(0);
    } else if (m && plan_idx >= sizeof plan_ms / sizeof plan_ms[0] && next_at_ms == 0 &&
               logring_total() != last_snap_total &&
               now - g_stats.last_http_ms > 3000 &&      /* not during a transfer */
               now - last_snap_ms >= (g_bb_writes < BB_FAST_WRITES ? BB_CHANGED_FAST_MS : BB_CHANGED_SLOW_MS)) {
        blackbox_trigger(0);
    }
    /* never block the USB IRQ (~250 ms flash write) while the host is
       talking to us: wait for 700 ms without SETUP packets */
    /* and never while the app does time-critical work (usbnic_set_busy) */
    if (next_at_ms && (int32_t)(now - next_at_ms) >= 0 && now - g_last_setup_ms > 700 &&
        !usbnic_app_busy()) {
        next_at_ms = 0;
        if (g_bb_writes < BB_MAX_WRITES) snapshot();
    }
}

bool blackbox_get(unsigned n, const char **data, int *len, uint32_t *session, uint32_t *uptime_ms) {
    if (n >= BB_SLOTS || n >= g_bb_session) return false;
    uint32_t want = g_bb_session - n;
    const bb_hdr_t *h = slot_hdr(want % BB_SLOTS);
    if (h->magic != BB_MAGIC || h->session != want || h->len > BB_SLOT_SIZE - sizeof *h) return false;
    *data = (const char *)(h + 1);
    *len = (int)h->len;
    *session = h->session;
    *uptime_ms = h->uptime_ms;
    return true;
}
