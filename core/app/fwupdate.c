/* SPDX-License-Identifier: Apache-2.0 */
/* Firmware update from the web UI (phase 6; docs/architecture.md, "Firmware
 * update").
 *
 *   GET  /api/fw          running slot, trial state, the other slot, the last
 *                         update (read-only)
 *   POST /api/fw/update   body = a .fw file (token + Origin, like every POST)
 *
 * Upload: the 512-byte header is checked first (format, hash, chip, board,
 * layout, fits the slot); a refused file changes nothing and the app keeps
 * running. Then the app's shutdown(), the other slot's first sector erased,
 * the image written sector by sector with its first sector last (until then
 * the slot holds no bootable image), read back against the SHA-256 in the
 * header, the update record written, and a reset into the new image on trial.
 *
 * Trial: the new image must see USB mounted, a DHCP lease and one HTTP
 * request from the leasing host within TRIAL_WINDOW_MS. Then it buys itself
 * (permanent) and erases the old slot's first sector. Otherwise it resets
 * without buying and the old image runs again ("reverted", final until the
 * next upload: the boot ROM never starts an unbought image on a normal boot).
 *
 * The record (layout.fwrec, two sectors of 256-byte entries, newest
 * sequence number wins) is what lets the image that runs after a reset know
 * what happened: in particular the old image, after a power loss between the
 * buy and the erase, sees that the new one was bought and boots it.
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blackbox.h"
#include "core_api.h"
#include "fw_header.h"
#include "logring.h"
#include "sha256.h"
#include "stats.h"
#include "tusb.h"
#include "usbnic/app.h"
#include "usbnic/port.h"
#include "usbnic_config.h"
#include "usbnic_version.h"

#define TRIAL_WINDOW_MS 120000u

/* Fault injection for the phase 6 step 4 tests (experiment builds only:
 * make exp EXP_DEFS="USBNIC_FW_FAULT=n"). At point n the image resets at
 * once, as a power cut would leave flash: no further slot or record write
 * (the flight-recorder snapshot goes to its own region). With
 * USBNIC_FW_FAULT_HANG=1 it hangs there instead. */
#ifdef USBNIC_FW_FAULT
#ifdef USBNIC_FW_FAULT_HANG         /* hang instead of resetting: the boot check's guard must catch it */
#define FAULT(n, what) do { if (USBNIC_FW_FAULT == (n)) { \
    LOG("fw: FAULT %d (%s): hanging now", (n), (what)); blackbox_snapshot_now(); for (;;) {} } } while (0)
#else
#define FAULT(n, what) do { if (USBNIC_FW_FAULT == (n)) { \
    LOG("fw: FAULT %d (%s): reset now", (n), (what)); blackbox_snapshot_now(); port_boot_mark_set(0, 0); \
    port_reboot(); } } while (0)
#endif
#else
#define FAULT(n, what) do { } while (0)
#endif
#define SECTOR          4096u
#define PAGE            256u

/* ---- the update record ---- */

#define REC_MAGIC 0x52574655u                       /* "UFWR" */
/* numbers are stored: append only */
enum { REC_NONE, REC_TRIAL, REC_FORWARD, REC_DONE, REC_REVERTED, REC_FAILED, REC_BOUGHT, REC_STATES };
static const char *const rec_state_name[REC_STATES] = {"none", "trial", "forwarding", "updated", "reverted", "failed",
                                                       "bought"};

enum {
    WHY_NONE, WHY_NO_MOUNT, WHY_NO_LEASE, WHY_NO_REQUEST, WHY_ABORTED, WHY_HASH, WHY_FLASH,
    WHY_NO_CONFIRM, WHY_FORWARD, WHY_VANISHED, WHY_BUY, WHY_NOT_TRIAL, WHY_APP_BUSY,
};
static const char *const why_text[] = {
    "",
    "no USB mount within 120 s",
    "no DHCP lease within 120 s",
    "no request from the host within 120 s",
    "upload aborted",
    "image hash mismatch after writing",
    "flash write failed",
    "the new image did not confirm itself (crash, reset or power loss on trial)",
    "booting the bought image failed",
    "the new image is gone from its slot (power lost while it was being accepted?)",
    "buying the image failed",
    "the image is not a trial image",
    "the app was busy for the whole trial (120 s)",
};

typedef struct {
    uint32_t magic, seq, state, why;
    int32_t  target, from;                          /* slots */
    uint32_t session, size;                         /* boot session that wrote it, image bytes */
    char     version[48], old_version[48];
    char     app[32], old_app[32];
    uint32_t tries;                                 /* REC_FORWARD: boots of the target so far */
    uint8_t  pad[56];
    uint32_t check;                                 /* first word of SHA-256(bytes 0..251) */
} fwrec_t;
_Static_assert(sizeof(fwrec_t) == PAGE, "one record entry per flash page");

#define REC_PER_SECTOR (SECTOR / PAGE)

static fwrec_t rec;                                 /* the newest entry */
static bool rec_valid;
static int rec_sector, rec_index;                   /* where it is */

static uint32_t rec_check(const fwrec_t *r) {
    uint8_t d[32];
    sha256(r, offsetof(fwrec_t, check), d);
    return (uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24;
}

static uint32_t rec_off(int sector, int index) {
    return port_flash_layout()->fwrec.offset + (uint32_t)sector * SECTOR + (uint32_t)index * PAGE;
}

static void rec_load(void) {
    fwrec_t r;
    rec_valid = false;
    for (int s = 0; s < 2; s++)
        for (int i = 0; i < (int)REC_PER_SECTOR; i++) {
            if (!port_flash_read(rec_off(s, i), &r, sizeof r)) continue;
            if (r.magic != REC_MAGIC || r.check != rec_check(&r)) continue;
            if (rec_valid && r.seq <= rec.seq) continue;
            rec = r;
            rec_valid = true;
            rec_sector = s;
            rec_index = i;
        }
}

static bool page_blank(uint32_t off) {
    uint32_t w[PAGE / 4];
    if (!port_flash_read(off, w, sizeof w)) return false;
    for (unsigned i = 0; i < PAGE / 4; i++)
        if (w[i] != 0xffffffffu) return false;
    return true;
}

/* Append r as the newest entry (seq, magic, check filled in). When the
 * sector is full, the other one is erased and used: the newest entry
 * always survives a power loss in that erase. */
static bool rec_write(fwrec_t *r) {
    int s = rec_valid ? rec_sector : 0, i = rec_valid ? rec_index + 1 : 0;
    if (i >= (int)REC_PER_SECTOR || !page_blank(rec_off(s, i))) {
        if (rec_valid) s ^= 1;
        i = 0;
        if (!page_blank(rec_off(s, 0)) && !port_flash_erase(rec_off(s, 0), SECTOR)) return false;
    }
    r->magic = REC_MAGIC;
    r->seq = rec_valid ? rec.seq + 1 : 1;
    r->session = g_bb_session;
    r->check = rec_check(r);
    port_boot_mark_set(1, port_boot_mark(1) * 100 + 50);       /* boot check: step 50 inside the caller's */
    fwrec_t back;
    if (!port_flash_program(rec_off(s, i), r, sizeof *r) || !port_flash_read(rec_off(s, i), &back, sizeof back) ||
        memcmp(&back, r, sizeof back) != 0) {
        LOG("fw: record write failed at 0x%lx", (unsigned long)rec_off(s, i));
        return false;
    }
    rec = *r;
    rec_valid = true;
    rec_sector = s;
    rec_index = i;
    return true;
}

static void copy_str(char *dst, size_t max, const char *src) {
    size_t i = 0;
    for (; src && src[i] && i < max - 1; i++) dst[i] = src[i];
    dst[i] = 0;
}

/* a new entry from the newest one with another state */
static void rec_set(uint32_t state, uint32_t why) {
    fwrec_t r = rec;
    r.state = state;
    r.why = why;
    rec_write(&r);
}

/* ---- slots ---- */

static bool supported;
static int running = -1;

static char slot_name(int s) { return s == 0 ? 'A' : s == 1 ? 'B' : '?'; }

static uint32_t slot_off(int s) {
    const port_flash_layout_t *l = port_flash_layout();
    return s == 1 ? l->image2.offset : l->image.offset;
}

/* the slot holds no bootable image after this (checked) */
static bool slot_kill(int s) {
    port_boot_mark_set(1, port_boot_mark(1) * 100 + 40);       /* boot check: step 40 inside the caller's */
    bool ok = port_flash_erase(slot_off(s), SECTOR);
    port_boot_mark_set(1, port_boot_mark(1) + 1);
    if (ok && port_fw_slot_state(s) == PORT_FW_EMPTY) return true;
    LOG("fw: erasing slot %c failed", slot_name(s));
    return false;
}

/* ---- boot: what the last update left ---- */

static bool trial, bought;
static uint32_t trial_start_ms;
static bool host_seen;                              /* a request from the leasing host */

/* The boot check runs before the main loop, so it guards itself: a 4 s
 * watchdog, and a mark (with the step reached) that survives the watchdog
 * reset. After two hung boots in a row the check is skipped, so the board
 * comes up on USB (with the reason in the log) instead of resetting forever. */
#define MARK_MAGIC 0x46570000u              /* "FW" | hung boots so far */
#define STEP(n) port_boot_mark_set(1, (n))

static void boot_check(void);
static uint32_t boot_mark;                  /* this boot's mark, while the check runs */

void fwupd_boot(void) {
    uint32_t m = port_boot_mark(0), at = port_boot_mark(1);
    unsigned hung = (m & 0xffff0000u) == MARK_MAGIC ? (unsigned)(m & 0xffffu) : 0;
    if (hung)
        LOG("fw: the update check hung on the last %u boot(s), at step %lu (watchdog reset)", hung,
            (unsigned long)at);
    if (hung >= 2) {
        LOG("fw: update check skipped on this boot; the update record is left as it is");
        port_boot_mark_set(0, 0);
        return;
    }
    boot_mark = MARK_MAGIC | (hung + 1);
    port_boot_mark_set(0, boot_mark);
    STEP(0);
    port_watchdog_start(4000);
    boot_check();
    port_boot_mark_set(0, 0);
}

static void boot_check(void) {
    const port_flash_layout_t *l = port_flash_layout();
    running = port_fw_running();
    supported = running >= 0 && l->fwrec.size >= 2 * SECTOR && l->erase_size == SECTOR;
    if (!supported) return;
    STEP(1);
    rec_load();
    STEP(2);
    int other = running ^ 1;
    LOG("fw: booted from slot %c (ROM flags 0x%02lx), slot %c: %s", slot_name(running),
        (unsigned long)port_fw_boot_flags(), slot_name(other),
        (const char *const[]){"empty", "trial image", "bought image"}[port_fw_slot_state(other)]);
    STEP(3);
    if (port_fw_on_trial()) {
        trial = true;
        trial_start_ms = port_time_ms();
        FAULT(6, "crash at the start of a trial");
        LOG("fw: on trial in slot %c: needs USB, a lease and a request from the host within %u s",
            slot_name(running), TRIAL_WINDOW_MS / 1000);
        if (!rec_valid || rec.state != REC_TRIAL || rec.target != running) {
            /* not from our upload (a slot-targeted UF2 dropped by hand): same rules */
            fwrec_t r = {0};
            r.state = REC_TRIAL;
            r.target = running;
            r.from = other;
            copy_str(r.version, sizeof r.version, USBNIC_VERSION);
            copy_str(r.app, sizeof r.app, USBNIC_APP_NAME);
            copy_str(r.old_version, sizeof r.old_version, "?");
            copy_str(r.old_app, sizeof r.old_app, "?");
            rec_write(&r);
        }
        return;
    }
    if (!rec_valid || (rec.state != REC_TRIAL && rec.state != REC_FORWARD && rec.state != REC_BOUGHT)) return;
    if (rec.target == running) {
        /* a normal boot starts only bought images: the update went through,
         * and a reset came before the old slot was erased (or the ROM erased
         * it when booting the bought image). "updated" only once the old slot
         * is verified empty; otherwise "bought", and the next boot tries again
         * (the ROM may pick either slot then: both rules here end on the new one). */
        STEP(10);
        if (port_fw_slot_state(other) != PORT_FW_EMPTY && !slot_kill(other)) {
            if (rec.state != REC_BOUGHT) rec_set(REC_BOUGHT, WHY_NONE);
            return;
        }
        LOG("fw: update to %s %s complete, running from slot %c", rec.app, rec.version, slot_name(running));
        rec_set(REC_DONE, WHY_NONE);
        return;
    }
    STEP(20);
    port_fw_slot_t st = port_fw_slot_state(rec.target);
    STEP(21);
    if (st == PORT_FW_BOUGHT && (rec.state != REC_FORWARD || rec.tries < 2)) {
        /* bought, then a reset before the old slot was erased: the ROM picks
         * this (old) slot on a tie. Boot the new one; the ROM erases this one
         * on that boot. A second try covers a power loss before that erase;
         * after that it is given up (below), so this never loops. */
        fwrec_t r = rec;
        r.tries = rec.state == REC_FORWARD ? rec.tries + 1 : 1;
        r.state = REC_FORWARD;
        r.why = WHY_NONE;
        LOG("fw: slot %c holds the bought update %s: booting it (try %lu)", slot_name(rec.target), rec.version,
            (unsigned long)r.tries);
        rec_write(&r);
        if (r.tries == 1) FAULT(7, "forwarding, before the first boot call");
        FAULT(8, "forwarding, before every boot call");
        blackbox_snapshot_now();
        port_boot_mark_set(0, 0);                   /* a reset on purpose, not a hang */
        port_fw_boot_slot(rec.target);              /* returns only if the ROM refused the call */
        port_boot_mark_set(0, boot_mark);
        LOG("fw: the boot call for slot %c returned: giving the update up", slot_name(rec.target));
    }
    uint32_t why = st == PORT_FW_BOUGHT ? WHY_FORWARD               /* forwarded, came back here */
                 : st == PORT_FW_TRIAL  ? (rec.why ? rec.why : WHY_NO_CONFIRM)
                 :                        WHY_VANISHED;
    STEP(30);
    if (st != PORT_FW_EMPTY) slot_kill(rec.target);
    STEP(31);
    LOG("fw: update to %s %s %s: %s; running %s from slot %c", rec.app, rec.version,
        st == PORT_FW_TRIAL ? "reverted" : "failed", why_text[why], USBNIC_VERSION, slot_name(running));
    STEP(32);
    rec_set(st == PORT_FW_TRIAL ? REC_REVERTED : REC_FAILED, why);
    STEP(33);
}

/* ---- trial: confirm or revert ---- */

void fwupd_http_request(uint32_t peer) {
    if (trial && !bought && g_stats.lease_active && peer == g_ids.ip_host) host_seen = true;
}

static uint32_t reboot_at_ms;                       /* 0: none */
static bool trial_app_down;                         /* the trial timeout shut the app down */
static int reboot_slot = -1;                        /* -1: plain reset */

static void trial_task(void) {
    bool mounted = tud_mounted(), leased = g_stats.lease_active;
    if (mounted && leased && host_seen && !usbnic_app_busy()) {
#if defined(USBNIC_FW_FAULT) && USBNIC_FW_FAULT == 9
        /* test only: keep the old slot's first sector, so that after the buy
         * both slots hold bought images (the state the forward path is for) */
        static uint8_t keep[SECTOR];
        port_flash_read(slot_off(running ^ 1), keep, SECTOR);
#endif
        if (!port_fw_buy()) {
            LOG("fw: buy failed: reverting");
            rec_set(REC_TRIAL, WHY_BUY);
            reboot_at_ms = port_time_ms() | 1;
            trial = false;
            return;
        }
        bought = true;
        trial = false;
        LOG("fw: good start (USB, lease, request from %s) after %lu ms: image bought; slot %c: %s",
            g_ids.host_ip_str, (unsigned long)(port_time_ms() - trial_start_ms), slot_name(running ^ 1),
            (const char *const[]){"empty", "trial image", "bought image"}[port_fw_slot_state(running ^ 1)]);
#if defined(USBNIC_FW_FAULT) && USBNIC_FW_FAULT == 9
        if (port_fw_slot_state(running ^ 1) == PORT_FW_EMPTY &&
            port_flash_erase(slot_off(running ^ 1), SECTOR) && port_flash_program(slot_off(running ^ 1), keep, SECTOR))
            LOG("fw: FAULT 9: slot %c's first sector put back: %s", slot_name(running ^ 1),
                port_fw_slot_state(running ^ 1) == PORT_FW_BOUGHT ? "bought image" : "not a bought image");
        FAULT(9, "both slots bought, before the record says so");
#endif
        FAULT(1, "bought, before the record says so");
        rec_set(REC_BOUGHT, WHY_NONE);              /* until the old slot is verified empty */
        FAULT(2, "bought and recorded, before the old slot is erased");
#ifdef USBNIC_FW_PAUSE_AFTER_BUY
        /* owner hand test (experiment builds only): unplug while the LED is
         * magenta, i.e. between the buy and the old slot's erase */
        LOG("fw: PAUSE: bought, old slot not erased yet: unplug now (LED magenta, %d s)", USBNIC_FW_PAUSE_AFTER_BUY);
        blackbox_snapshot_now();
        port_status_led_override(true, 40, 0, 40);
        for (uint32_t t0 = port_time_ms(); port_time_ms() - t0 < USBNIC_FW_PAUSE_AFTER_BUY * 1000u;)
            port_watchdog_feed();
        port_status_led_override(false, 0, 0, 0);
        LOG("fw: PAUSE over: not unplugged, going on");
#endif
        int other = running ^ 1;
        bool killed = slot_kill(other);
        FAULT(3, "old slot erased, before \"updated\"");
        if (killed) rec_set(REC_DONE, WHY_NONE);
        else LOG("fw: slot %c is erased at the next boot", slot_name(other));
        return;
    }
    if (port_time_ms() - trial_start_ms < TRIAL_WINDOW_MS) return;
    uint32_t why = !mounted ? WHY_NO_MOUNT : !leased ? WHY_NO_LEASE : !host_seen ? WHY_NO_REQUEST : WHY_APP_BUSY;
    LOG("fw: trial over, %s: reverting to slot %c", why_text[why], slot_name(running ^ 1));
    /* the app may still be busy (WHY_APP_BUSY: a second core running from
     * flash, a pulse on its way): shut it down before the record write */
    app_glue_shutdown();
    trial_app_down = true;
    rec_set(REC_TRIAL, why);                        /* the old image reports it */
    trial = false;
    reboot_at_ms = port_time_ms() | 1;
}

/* ---- upload: POST /api/fw/update ---- */

enum { PH_HEADER, PH_BODY, PH_REFUSED, PH_FAILED };

static struct {
    usbnic_req_t *req;
    int           phase;
    int           status;           /* PH_REFUSED: the HTTP status */
    char          why[96];
    uint8_t       hdr[FWH_SIZE];
    uint32_t      pos, len;         /* file bytes seen, Content-Length */
    fwh_t         fw;
    int           pi;               /* the payload for the target slot: index, */
    uint32_t      p_off, p_size;    /* where in the file, size */
    int           target;
    uint8_t      *sec0, *sec;       /* the first sector (written last), the current one */
    bool          shut;             /* app shutdown() done */
} U;
static bool updating;               /* from the shutdown to the reset */

static void up_release(void) {
    free(U.sec0);
    free(U.sec);
    U.sec0 = U.sec = NULL;
    U.req = NULL;
}

static void refuse(int status, const char *why) {
    U.phase = PH_REFUSED;
    U.status = status;
    copy_str(U.why, sizeof U.why, why);
    LOG("fw: update refused (%d): %s", status, why);
}

/* after shutdown(): nothing to go back to but a reset */
static void fail(uint32_t why) {
    if (U.phase == PH_FAILED) return;
    U.phase = PH_FAILED;
    copy_str(U.why, sizeof U.why, why_text[why]);
    LOG("fw: update failed: %s; rebooting into %s", why_text[why], USBNIC_VERSION);
    slot_kill(U.target);
    fwrec_t r = {0};
    r.state = REC_FAILED;
    r.why = why;
    r.target = U.target;
    r.from = running;
    r.size = U.p_size;
    copy_str(r.version, sizeof r.version, U.fw.version);
    copy_str(r.app, sizeof r.app, U.fw.app);
    copy_str(r.old_version, sizeof r.old_version, USBNIC_VERSION);
    copy_str(r.old_app, sizeof r.old_app, USBNIC_APP_NAME);
    rec_write(&r);
    reboot_slot = -1;
    reboot_at_ms = (port_time_ms() + 1000) | 1;
}

static void header_done(void) {
    char why[96];
    if (!fwh_parse(U.hdr, &U.fw, why, sizeof why)) { refuse(400, why); return; }
    if (U.fw.file_size != U.len) { refuse(400, "upload size differs from the .fw header"); return; }
    const port_flash_layout_t *l = port_flash_layout();
    U.target = running ^ 1;
    int pi = fwh_select(&U.fw, USBNIC_CHIP_NAME, USBNIC_BOARD_NAME, l->boot.size / 1024, l->image.size / 1024,
                        port_fw_payload_kind(U.target), l->image.size, why, sizeof why);
    if (pi < 0) { refuse(422, why); return; }
    /* the state may have changed while the header arrived */
    uint32_t job;
    const char *act = action_running(&job);
    if (act) { snprintf(why, sizeof why, "job %lu (%s) is running", (unsigned long)job, act); refuse(409, why); return; }
    if (usbnic_app_busy()) { refuse(409, "the app is busy"); return; }
    U.pi = pi;
    U.p_off = U.fw.payload[pi].offset;
    U.p_size = U.fw.payload[pi].size;
    LOG("fw: %s %s (%s) accepted: %lu-byte image -> slot %c; app shutdown", U.fw.app, U.fw.version, U.fw.date,
        (unsigned long)U.p_size, slot_name(U.target));
    updating = true;
    app_glue_shutdown();                            /* before the first erase */
    U.shut = true;
    LOG("fw: app is down; erasing slot %c", slot_name(U.target));
    if (!slot_kill(U.target)) { fail(WHY_FLASH); return; }
    U.phase = PH_BODY;
}

/* one sector of the payload is complete (k > 0: write it now; 0: later) */
static void sector_done(uint32_t k) {
    if (k == 0) return;
    uint32_t off = slot_off(U.target) + k * SECTOR;
    if (!port_flash_erase(off, SECTOR) || !port_flash_program(off, U.sec, SECTOR)) fail(WHY_FLASH);
    memset(U.sec, 0xff, SECTOR);
    if (k == 8) FAULT(4, "upload, after 8 sectors");
}

/* Why an update cannot start now (NULL: it can). Also shown by GET /api/fw,
 * so the page can say so before it sends the file. */
static const char *blocker(int *status, char *buf, size_t n) {
    uint32_t job;
    const char *act = action_running(&job);
    *status = 409;
    if (!supported) { *status = 501; return "firmware update needs the A/B layout (install UF2)"; }
    if (trial) return "the running image is on trial: wait until it is confirmed";
    if (U.req || updating || reboot_at_ms) return "an update is already running";
    if (g_bootsel_at_ms) return "a reboot to the bootloader is pending";
    if (act) { snprintf(buf, n, "job %lu (%s) is running", (unsigned long)job, act); return buf; }
    if (usbnic_app_busy()) return "the app is busy";
    return NULL;
}

static int up_begin(usbnic_req_t *r, uint32_t len) {
    char buf[64];
    int st;
    const char *why = blocker(&st, buf, sizeof buf);
    if (!why && len < FWH_SIZE + PAGE) { why = "file too short for a .fw"; st = 400; }
    if (!why && len > FWH_SIZE + 4 * port_flash_layout()->image.size) { why = "file too large"; st = 413; }
    if (!why) {
        memset(&U, 0, sizeof U);
        U.sec0 = malloc(SECTOR);
        U.sec = malloc(SECTOR);
        if (!U.sec0 || !U.sec) { up_release(); why = "memory"; st = 503; }
    }
    if (why) {
        LOG("fw: update refused (%d): %s", st, why);
        usbnic_resp_printf(r, st, "application/json", "{\"ok\":false,\"why\":\"%s\"}", why);
        return st;
    }
    memset(U.sec0, 0xff, SECTOR);
    memset(U.sec, 0xff, SECTOR);
    U.req = r;
    U.len = len;
    U.phase = PH_HEADER;
    LOG("fw: upload of %lu bytes", (unsigned long)len);
    return 0;
}

static size_t up_data(usbnic_req_t *r, const void *p, size_t len) {
    (void)r;
    const uint8_t *b = p;
    size_t n = len;
    while (n) {
        if (U.phase == PH_HEADER) {
            size_t take = FWH_SIZE - U.pos < n ? FWH_SIZE - U.pos : n;
            memcpy(U.hdr + U.pos, b, take);
            U.pos += (uint32_t)take; b += take; n -= take;
            if (U.pos == FWH_SIZE) header_done();
            continue;
        }
        if (U.phase != PH_BODY || U.pos >= U.p_off + U.p_size) break;   /* discard the rest */
        if (U.pos < U.p_off) {                                         /* another slot's payload */
            size_t skip = U.p_off - U.pos < n ? U.p_off - U.pos : n;
            U.pos += (uint32_t)skip; b += skip; n -= skip;
            continue;
        }
        uint32_t q = U.pos - U.p_off, in = q % SECTOR;
        size_t take = n;
        if (take > SECTOR - in) take = SECTOR - in;
        if (take > U.p_size - q) take = U.p_size - q;
        memcpy((q < SECTOR ? U.sec0 : U.sec) + in, b, take);
        U.pos += (uint32_t)take; b += take; n -= take;
        q += (uint32_t)take;
        if (q % SECTOR == 0 || q == U.p_size) sector_done((q - 1) / SECTOR);
    }
    return len;
}

/* the payload in the slot (first sector from RAM) against its SHA-256 */
static bool verify(void) {
    sha256_t s;
    uint8_t d[32];
    sha256_init(&s);
    uint32_t first = U.p_size < SECTOR ? U.p_size : SECTOR;
    sha256_update(&s, U.sec0, first);
    for (uint32_t o = SECTOR; o < U.p_size; o += SECTOR) {
        uint32_t k = U.p_size - o < SECTOR ? U.p_size - o : SECTOR;
        if (!port_flash_read(slot_off(U.target) + o, U.sec, k)) return false;
        sha256_update(&s, U.sec, k);
    }
    sha256_final(&s, d);
    return memcmp(d, U.fw.payload[U.pi].sha256, 32) == 0;
}

static void up_end(usbnic_req_t *r, bool complete) {
    if (!complete) {
        if (U.shut) fail(WHY_ABORTED);
        else LOG("fw: upload aborted before the image (nothing changed)");
        up_release();
        return;
    }
    if (U.phase == PH_HEADER) refuse(400, "file too short for a .fw");
    if (U.phase == PH_BODY) {
        if (U.pos < U.p_off + U.p_size) fail(WHY_ABORTED);
        else if (!verify()) fail(WHY_HASH);
        else {
            uint32_t base = slot_off(U.target);
            uint8_t *back = U.sec;
            if (!port_flash_program(base, U.sec0, SECTOR) || !port_flash_read(base, back, SECTOR) ||
                memcmp(back, U.sec0, SECTOR) != 0)
                fail(WHY_FLASH);
            else if (port_fw_slot_state(U.target) != PORT_FW_TRIAL)
                fail(WHY_NOT_TRIAL);    /* a bought image would replace this one without a trial */
        }
    }
    if (U.phase == PH_REFUSED) {
        usbnic_resp_printf(r, U.status, "application/json", "{\"ok\":false,\"why\":\"%s\"}", U.why);
        up_release();
        return;
    }
    if (U.phase == PH_FAILED) {
        usbnic_resp_printf(r, 500, "application/json", "{\"ok\":false,\"why\":\"%s\",\"rebooting\":\"%s\"}",
                           U.why, USBNIC_VERSION);
        up_release();
        return;
    }
    fwrec_t rc = {0};
    rc.state = REC_TRIAL;
    rc.target = U.target;
    rc.from = running;
    rc.size = U.p_size;
    copy_str(rc.version, sizeof rc.version, U.fw.version);
    copy_str(rc.app, sizeof rc.app, U.fw.app);
    copy_str(rc.old_version, sizeof rc.old_version, USBNIC_VERSION);
    copy_str(rc.old_app, sizeof rc.old_app, USBNIC_APP_NAME);
    if (!rec_write(&rc)) {
        fail(WHY_FLASH);
        usbnic_resp_printf(r, 500, "application/json", "{\"ok\":false,\"why\":\"%s\",\"rebooting\":\"%s\"}",
                           U.why, USBNIC_VERSION);
        up_release();
        return;
    }
    LOG("fw: slot %c written and verified (%s %s): rebooting into it on trial", slot_name(U.target), U.fw.app,
        U.fw.version);
    FAULT(5, "trial record written, before the reset into the slot");
    usbnic_resp_printf(r, 200, "application/json",
                       "{\"ok\":true,\"rebooting\":\"trial\",\"slot\":\"%c\",\"app\":\"%s\",\"version\":\"%s\","
                       "\"window_s\":%u}",
                       slot_name(U.target), U.fw.app, U.fw.version, TRIAL_WINDOW_MS / 1000);
    reboot_slot = U.target;
    reboot_at_ms = (port_time_ms() + 500) | 1;
    up_release();
}

static const usbnic_post_ops_t update_ops = {up_begin, up_data, up_end};

/* ---- GET /api/fw ---- */

static const char *slot_state_name(port_fw_slot_t s) {
    return s == PORT_FW_TRIAL ? "trial" : s == PORT_FW_BOUGHT ? "bought" : "empty";
}

static void get_fw(usbnic_req_t *r) {
    char b[1024];
    json_t j;
    const port_flash_layout_t *l = port_flash_layout();
    json_init(&j, b, sizeof b);
    json_obj(&j, NULL);
    json_bool(&j, "supported", supported);
    json_str(&j, "chip", USBNIC_CHIP_NAME);
    json_str(&j, "board", USBNIC_BOARD_NAME);
    json_str(&j, "app", USBNIC_APP_NAME);
    json_str(&j, "version", USBNIC_VERSION);
    json_str(&j, "date", USBNIC_SOURCE_DATE);
    if (supported) {
        char slot[2] = {slot_name(running), 0};
        json_str(&j, "slot", slot);
        json_str(&j, "other", slot_state_name(port_fw_slot_state(running ^ 1)));
    } else {
        json_str(&j, "slot", NULL);
        json_str(&j, "other", NULL);
    }
    json_u32(&j, "slot_size", l->image.size);
    json_u32(&j, "boot_kb", l->boot.size / 1024);
    json_u32(&j, "slot_kb", l->image.size / 1024);
    json_bool(&j, "trial", trial);
    uint32_t el = port_time_ms() - trial_start_ms;
    json_u32(&j, "trial_left_s", trial && el < TRIAL_WINDOW_MS ? (TRIAL_WINDOW_MS - el) / 1000 : 0);
    json_u32(&j, "window_s", TRIAL_WINDOW_MS / 1000);
    json_bool(&j, "updating", fwupd_active());
    char bbuf[64];
    int bst;
    json_str(&j, "blocked", blocker(&bst, bbuf, sizeof bbuf));   /* why an upload would be refused, or null */
    json_u32(&j, "bytes", U.req ? U.pos : 0);
    json_u32(&j, "size", U.req ? U.len : 0);
    if (rec_valid) {
        char t[2] = {slot_name(rec.target), 0}, f[2] = {slot_name(rec.from), 0};
        json_obj(&j, "last");
        json_u32(&j, "seq", rec.seq);
        json_str(&j, "state", rec.state < REC_STATES ? rec_state_name[rec.state] : "?");
        json_str(&j, "why", rec.why < sizeof why_text / sizeof why_text[0] ? why_text[rec.why] : "?");
        json_str(&j, "from", f);
        json_str(&j, "to", t);
        json_str(&j, "app", rec.app);
        json_str(&j, "version", rec.version);
        json_str(&j, "old_app", rec.old_app);
        json_str(&j, "old_version", rec.old_version);
        json_u32(&j, "size", rec.size);
        json_u32(&j, "session", rec.session);
        json_obj_end(&j);
    } else {
        json_str(&j, "last", NULL);
    }
    json_obj_end(&j);
    if (json_ok(&j)) usbnic_resp_printf(r, 200, "application/json", "%s", b);
    else usbnic_resp_printf(r, 500, "application/json", "{\"ok\":false,\"why\":\"fw json\"}");
}

/* ---- core hooks ---- */

bool fwupd_active(void) { return updating || U.req != NULL || reboot_at_ms; }
bool fwupd_on_trial(void) { return trial; }

void fwupd_api_init(void) {
    usbnic_http_get("/api/fw", get_fw);
    usbnic_http_post("/api/fw/update", &update_ops, FWH_SIZE + 4 * port_flash_layout()->image.size);
}

void fwupd_task(void) {
    if (trial && !bought) trial_task();
    if (reboot_at_ms && (int32_t)(port_time_ms() - reboot_at_ms) >= 0) {
        if (reboot_slot >= 0) LOG("fw: rebooting into slot %c (trial)", slot_name(reboot_slot));
        else LOG("fw: rebooting");
        if (!U.shut && !trial_app_down) app_glue_shutdown();   /* trial revert: pins safe first */
        blackbox_snapshot_now();
        if (reboot_slot >= 0 && !port_fw_boot_slot(reboot_slot))
            LOG("fw: the boot call for slot %c returned: plain reboot (the update reverts)", slot_name(reboot_slot));
        port_reboot();
    }
}
