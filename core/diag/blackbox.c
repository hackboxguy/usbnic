/* SPDX-License-Identifier: Apache-2.0 */
#include "blackbox.h"

#include <stdio.h>
#include <string.h>

#include "tusb.h"
#include "usbnic/app.h"
#include "usbnic/port.h"

#include "logring.h"
#include "stats.h"
#include "core_api.h"
#include "quiet_gate.h"
#include "usbtrace.h"

#define BB_MAGIC      0x58425250u          /* "PRBX" */
#define BB_MAX_WRITES 24                   /* per boot, bounds flash wear */
#define BB_PAGE       256u                 /* write unit; a multiple of the port's write_size */

typedef struct {
    uint32_t magic, session, uptime_ms, len;
} bb_hdr_t;

uint32_t g_bb_session, g_bb_writes;
quiet_gate_t g_quiet;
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
/* One snapshot is written over several main-loop passes (task): one erase
 * sector, or up to STEP_US of page writes, per pass, so no pass is longer
 * than one sector erase (rp2: 15-90 ms, interrupts off) and the app's task
 * runs in between (tapster samples a readback line by polling). While the
 * app is busy the write pauses. blackbox_snapshot_now() (before a reboot)
 * writes in one go. */
#define STEP_US 10000u

static struct {
    bool     on;
    bb_hdr_t h;
    uint32_t start, n, total;      /* text: logring positions, length; bytes in the slot */
    uint32_t erased, off;          /* progress: bytes erased; next page (page 0, with the
                                      header, goes last: a slot is valid only when whole) */
} wr;

static void wr_begin(void) {
    bb_hdr_t h = {BB_MAGIC, g_bb_session, port_time_ms(), 0};
    size_t room = slot_size - sizeof h;
    size_t n = logring_used() < room ? logring_used() : room;
    h.len = (uint32_t)n;
    wr.h = h;
    wr.n = (uint32_t)n;
    wr.start = logring_total() - (uint32_t)n;           /* newest n bytes */
    wr.total = (uint32_t)(sizeof h + n);
    wr.erased = 0;
    wr.off = BB_PAGE;
    wr.on = true;
    last_snap_total = logring_total();
    last_snap_ms = h.uptime_ms;
}

static bool wr_page(uint32_t off) {
    uint32_t page[BB_PAGE / 4];
    uint8_t *pg = (uint8_t *)page;
    size_t k = 0;
    memset(pg, 0xFF, BB_PAGE);
    if (off == 0) { memcpy(pg, &wr.h, sizeof wr.h); k = sizeof wr.h; }
    uint32_t text = off + (uint32_t)k - (uint32_t)sizeof wr.h;
    size_t want = BB_PAGE - k;
    if (text + want > wr.n) want = wr.n - text;
    size_t got = logring_read(wr.start + text, (char *)pg + k, want);
    if (got < want) memset(pg + k + got, ' ', want - got);  /* overwritten meanwhile (rare) */
    return port_slot_write(my_slot, off, pg, BB_PAGE);
}

/* one pass worth of work; true when the snapshot is complete or failed */
static bool wr_step(bool all) {
    uint32_t sector = port_flash_layout()->erase_size;
    uint32_t need = (wr.total + sector - 1) / sector * sector;   /* only the sectors used */
    if (wr.erased < need) {
        uint32_t len = all ? need - wr.erased : sector;
        if (!port_slot_erase_range(my_slot, wr.erased, len)) return wr.on = false, true;
        wr.erased += len;
        if (!all) return false;
    }
    uint32_t t0 = port_time_us();
    while (wr.off < wr.total) {
        if (!wr_page(wr.off)) return wr.on = false, true;
        wr.off += BB_PAGE;
        if (!all && port_time_us() - t0 >= STEP_US) return false;
    }
    if (!wr_page(0)) return wr.on = false, true;      /* the header: now valid */
    wr.on = false;
    g_bb_writes++;
    return true;
}

/* all at once, with the newest text (one in progress starts over: the last
 * lines before a reboot must be in it) */
static void snapshot(void) {
    if (!nslots) return;
    wr_begin();
    wr_step(true);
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
    /* not between the sectors of a firmware upload: it stalls the upload,
       and the update writes its own snapshot before the reboot */
    if (fwupd_active()) return;
    bool due = next_at_ms && (int32_t)(now - next_at_ms) >= 0;
    if (!wr.on && due && (g_bb_writes >= BB_MAX_WRITES || !nslots)) {
        next_at_ms = 0;                                  /* nothing to write it to */
        due = false;
    }
    /* Hard blocks: never stop the USB IRQ (~250 ms flash write) while the
       host is talking to us (700 ms without SETUP packets), and never while
       the app does time-critical work (usbnic_set_busy). The soft one, capped:
       the app wants quiet (usbnic_set_quiet_wanted, quiet_gate.h). */
    bool blocked = now - g_last_setup_ms <= 700 || usbnic_app_busy();
    uint32_t forced = g_quiet.forced_n;
    if (!quiet_gate_step(&g_quiet, usbnic_quiet_wanted(), wr.on || due, blocked,
                         usbnic_app.quiet_break_ok, now))
        return;
    if (g_quiet.forced_n != forced)                      /* before wr_begin: in this snapshot */
        LOG("bb: quiet hold over %u s: this write goes ahead", (unsigned)(QUIET_CAP_MS / 1000));
    if (wr.on) {                                         /* a snapshot in progress */
        wr_step(false);
        return;
    }
    next_at_ms = 0;
    wr_begin();
    wr_step(false);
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
