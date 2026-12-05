/* SPDX-License-Identifier: Apache-2.0 */
#include "blackbox.h"

#include <stdio.h>
#include <string.h>

#include "tusb.h"
#include "usbnic/port.h"

#include "logring.h"
#include "stats.h"
#include "core_api.h"
#include "usbtrace.h"

#define BB_MAGIC      0x58425250u          /* "PRBX" */
#define BB_MAX_WRITES 24                   /* per boot, bounds flash wear */
#define BB_PAGE       256u                 /* write unit; a multiple of the port's write_size */

typedef struct {
    uint32_t magic, session, uptime_ms, len;
} bb_hdr_t;

uint32_t g_bb_session, g_bb_writes;
static unsigned nslots;
static uint32_t slot_size;
static unsigned my_slot;
static uint32_t next_at_ms;                /* 0 = nothing scheduled */
static bool was_mounted;
static uint32_t mount_ms;
static uint8_t plan_idx;
static uint32_t last_snap_ms;
static uint32_t last_snap_total;

unsigned blackbox_slots(void) { return nslots; }

static bool slot_hdr(unsigned s, bb_hdr_t *h) {
    return port_slot_read(s, 0, h, sizeof *h) && h->magic == BB_MAGIC &&
           h->session != 0xFFFFFFFFu && h->len <= slot_size - sizeof *h;
}

void blackbox_init(void) {
    nslots = port_slot_count();
    if (nslots > 8) nslots = 8;            /* /api/bb0..7.txt */
    slot_size = port_slot_size();
    _Static_assert(BB_PAGE % 4 == 0, "page");
    uint32_t max = 0;
    bb_hdr_t h;
    for (unsigned s = 0; s < nslots; s++)
        if (slot_hdr(s, &h) && h.session > max) max = h.session;
    g_bb_session = max + 1;
    my_slot = nslots ? g_bb_session % nslots : 0;
}

/* The snapshot is written page by page straight from the log ring (no
 * staging buffer). Erase and each page write block interrupts briefly
 * (rp2: ~50 ms per 4 KB sector, ~1 ms per page); interrupts run in between.
 * The ring cannot move under us: LOG() is main-loop only (logring.h; a LOG
 * from an interrupt is dropped and counted) and this function does not log. */
static void snapshot(void) {
    if (!nslots) return;
    bb_hdr_t h = {BB_MAGIC, g_bb_session, port_time_ms(), 0};
    size_t room = slot_size - sizeof h;
    size_t n = logring_used() < room ? logring_used() : room;
    h.len = (uint32_t)n;
    uint32_t start = logring_total() - (uint32_t)n;   /* newest n bytes */
    last_snap_total = logring_total();
    last_snap_ms = h.uptime_ms;
    uint32_t total = (uint32_t)(sizeof h + n);

    if (!port_slot_erase(my_slot)) return;
    uint32_t page[BB_PAGE / 4];
    for (uint32_t off = 0; off < total; off += BB_PAGE) {
        uint8_t *pg = (uint8_t *)page;
        size_t k = 0;
        memset(pg, 0xFF, BB_PAGE);
        if (off == 0) { memcpy(pg, &h, sizeof h); k = sizeof h; }
        uint32_t text = off + (uint32_t)k - (uint32_t)sizeof h;   /* offset into the text */
        size_t want = BB_PAGE - k;
        if (text + want > n) want = n - text;
        logring_read(start + text, (char *)pg + k, want);
        if (!port_slot_write(my_slot, off, pg, BB_PAGE)) return;
    }
    g_bb_writes++;
}

void blackbox_snapshot_now(void) { snapshot(); }

void blackbox_trigger(uint32_t delay_ms) {
    uint32_t at = port_time_ms() + delay_ms;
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
    uint32_t now = port_time_ms();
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

bool blackbox_get(unsigned n, uint32_t *len, uint32_t *session, uint32_t *uptime_ms) {
    if (n >= nslots || n >= g_bb_session) return false;
    uint32_t want = g_bb_session - n;
    bb_hdr_t h;
    if (!slot_hdr(want % nslots, &h) || h.session != want) return false;
    *len = h.len;
    *session = h.session;
    *uptime_ms = h.uptime_ms;
    return true;
}

bool blackbox_read(unsigned n, uint32_t session, uint32_t off, void *buf, size_t len) {
    bb_hdr_t h;
    if (n >= nslots || !slot_hdr(session % nslots, &h) || h.session != session ||
        off > h.len || len > h.len - off)
        return false;
    return port_slot_read(session % nslots, (uint32_t)sizeof h + off, buf, len);
}
