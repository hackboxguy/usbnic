/* SPDX-License-Identifier: Apache-2.0 */
/* can: a CAN interface for the attached PC. An MCP2515-compatible
 * controller on SPI, run by the second core while the bus is open; slcan
 * over TCP (port 3333) for python-can, SocketCAN (slcand through socat) and
 * other slcan tools; the page opens and closes the bus and shows its state.
 *
 * Core split. Core 1 owns the controller while the bus is open: it reads
 * received frames as soon as INT goes low (a frame is ~47 us at 1 Mbit/s,
 * the controller holds two), loads frames to send, and reads the error
 * state every 10 ms. Frames cross between the cores through two
 * single-producer rings (can_ring.h). Core 0 runs everything else: slcan,
 * the page, the network. Core 1 runs only while the bus is open; closed,
 * the controller is in configuration mode, which is off the bus.
 *
 * Flash. Core 1 executes from flash, so nothing may write flash while it
 * runs (usbnic/port.h). While the bus is open the app holds
 * usbnic_set_busy(): no flight-recorder write, no update start, no buy (an
 * update's trial that stays busy for 120 s reverts). shutdown() closes the
 * bus and stops core 1 before an update's first erase and before the
 * snapshot every reboot writes; the port's flash writes refuse while core 1
 * runs, as a last guard.
 *
 * The view (WebSocket channel can.frames, can_view.h): every frame core 0
 * pops from the receive ring also goes, packed in batches, to a subscribed
 * page, whoever opened the bus and whether or not an slcan client is
 * connected. Sent frames appear too: core 1 confirms each from the
 * controller (mcp_tx_done) and, while a page watches, pushes a copy marked
 * CAN_TXD into the receive ring, only while the ring is below 3/4 full so
 * that an echo never takes the room a received frame needs (else it is
 * dropped and counted: echo_drops). slcan never gets the echoes, and never
 * waits for the view: one full batch may wait for the stream while the
 * next fills; with both taken a frame is lost for the view only
 * (view_drops). Listen-only never transmits, so the view shows no
 * TX there. Once a second the channel also gets a status line (text JSON).
 *
 * Who owns the bus: slcan wins. slcan's O/L takes a bus the page opened (same
 * mode and rate: handed over without reopening, no frame lost; else closed
 * and reopened with slcan's settings); its S while the page has the bus is
 * kept for its O; C closes the bus whoever opened it. The page cannot change
 * or close a bus slcan opened (409); turning slcan off ends the client and
 * with it the bus.
 *
 * Overflow counters: "controller" (the MCP2515's two receive buffers were
 * full: core 1 too slow, should not happen), "ring" (the receive ring
 * between the cores was full: the PC or the network did not keep up),
 * "network" (lines the TCP connection refused although the space was
 * checked: should stay 0). "no_client" counts frames received while no
 * slcan client was connected: not an error. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "can_ring.h"
#include "can_timing.h"
#include "can_view.h"
#include "logring.h"
#include "mcp2515.h"
#include "slcan.h"
#include "usbnic/app.h"
#include "usbnic/port.h"
#include "usbnic/tcp.h"

#define SLCAN_PORT     3333
#ifndef CAN_SPI_HZ
#define CAN_SPI_HZ     10000000u           /* MCP2515 maximum; lower for a bring-up build */
#endif
#define STATUS_US      10000u              /* core 1 reads the error state */
#define TX_STALL_MS    1000u               /* frames queued, none sent: "tx stalled" */
#define CORE1_STALL_MS 100u                /* core 1 made no loop: the bus is closed */
#define ECHO_LIMIT     (CAN_RING_SIZE * 3 / 4)   /* TX echoes only below this ring fill */
#define VIEW_BATCH_MS  20u                 /* a batch goes at the latest this long after its first frame */
#define VIEW_STATUS_MS 1000u

typedef enum { BUS_CLOSED, BUS_NORMAL, BUS_LISTEN, BUS_LOOPBACK } bus_mode_t;
static const char *const mode_name[] = {"closed", "normal", "listen-only", "loopback"};

/* ---- shared with core 1 ---- */
static can_ring_t rxq, txq;              /* rxq: core 1 -> 0, txq: core 0 -> 1 */
static mcp_t M;
static struct {
    volatile bool stop, stopped;
    volatile bool may_send;              /* normal or loopback */
    volatile bool tap_tx;                /* a page watches: echo confirmed TX frames into rxq */
    volatile uint32_t loops, rx, seq;
    volatile uint32_t tx;                /* confirmed sent (TXREQ cleared by the controller) */
    volatile uint32_t tx_loaded;         /* loaded into a TX buffer */
    volatile uint32_t echo_drops;        /* TX echoes not pushed: ring at 3/4 */
    mcp_status_t st;                     /* written between two seq increments */
    volatile uint8_t pending;            /* buffers loaded and not sent */
    volatile uint32_t int_missed;        /* a frame waited, INT high (before and after): wrong pin */
    volatile uint32_t int_stuck;         /* INT low, nothing waited (before and after): wrong pin */
} K;

/* ---- core 0 ---- */
static struct {
    bus_mode_t mode;
    const char *opened_by;               /* "page" or "slcan" */
    uint32_t bitrate;
    can_timing_t timing;
    bool controller_ok;
    uint32_t opens, no_client, net_drops, malformed, tx_full_holds;
    uint32_t last_loops, loops_ms, last_tx, tx_ms;
    bool tx_stalled;
    const char *last_close;
} A = {.bitrate = 500000, .last_close = "not opened since boot"};

static int sl_svc = -1;
static struct {
    usbnic_tcp_conn_t *c;
    slcan_lines_t lines;
    bool ts;
    uint8_t flags;                       /* F: sticky until read */
    bool held;                           /* input waits for the TX queue (SL_RESUME_ROOM) */
    uint32_t held_ms;                    /* the queue last moved while held (ms) */
    uint32_t held_loaded;                /* K.tx_loaded then */
    uint32_t bitrate;                    /* S while the page had the bus: for slcan's O (0: none) */
} S;

/* the view (core 0): the batch being filled, and at most one full batch
 * waiting for the WebSocket, so a short stall of the stream loses nothing
 * and nothing waits in rxq (slcan never waits for the view) */
static can_view_t VBUF[2];
static can_view_t *VB = &VBUF[0];
static can_view_t *VW;                  /* full, not yet taken by the stream (NULL: none) */
static struct {
    int ch;
    bool on;
    uint8_t flags;                       /* CAN_VIEW_F_* for the next batch */
    uint32_t echo_seen, status_ms;
    uint32_t frames, drops, batches, status_sent;
} V = {.ch = -1};

/* While the TX queue is full, input waits (TCP slows the client down: slcand
 * and python-can ignore BEL, so a refused frame would be lost). No frame
 * leaving the queue for this long means the bus does not take frames (no
 * ACK, bus-off): then frames are answered BEL again, so C, F and the rest
 * still get through. Timed from the last frame that left, not from the
 * start of the wait: at 10 kbit/s SL_RESUME_ROOM frames take about 1 s. */
#define SL_FULL_HOLD_MS 200
/* Once full, input waits until this many frames fit again (80 lines of a
 * standard 8-byte frame are 1760 B, more than a TCP segment). Taken frame by
 * frame, the window opens a few bytes at a time, the client answers with
 * many small segments, more than the receive hold keeps (core rx_hold.h);
 * the segment refused then drops the rest until a retransmit timeout. At
 * 1 Mbit/s that halved PC->bus (3.4-3.7k frames/s instead of 7.4k). */
#define SL_RESUME_ROOM 80

static void cs(bool high) { port_pins_write(1u << USBNIC_CAN_CS, high ? 1u << USBNIC_CAN_CS : 0); }

static void spi_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t n) {
    (void)ctx;
    cs(false);
    port_spi_xfer(USBNIC_CAN_SPI, tx, rx, n);
    cs(true);
}

static void spi_delay(void *ctx, uint32_t us) {
    (void)ctx;
    for (uint32_t t0 = port_time_us(); port_time_us() - t0 < us;) {}
}

/* ---- core 1: owns the controller while the bus is open ---- */

#ifdef CAN_EXP_RXDIAG
static volatile uint32_t exp_pass_max, exp_pass_n200;   /* longest pass (us), passes over 200 us */
static volatile uint32_t exp_plain_max, exp_plain_n200;  /* the same for passes without the status read */
static bool exp_status_pass;
#endif

static void core1_main(void) {
    uint32_t next_status = port_time_us();
#ifdef CAN_EXP_RXDIAG
    uint32_t exp_t = port_time_us();
    exp_pass_max = exp_pass_n200 = exp_plain_max = exp_plain_n200 = 0;
#endif
    while (!K.stop) {
        can_frame_t f;
        /* up to 4 frames per pass; INT is low while a frame waits (the
         * frame read together with RXB0's is held in the driver) */
        for (int n = 0; n < 4 && (M.has_held || !port_pin_read(USBNIC_CAN_INT)) && mcp_rx(&M, &f); n++) {
            f.t_us = port_time_us64();
            if (can_ring_push(&rxq, &f)) K.rx++;
        }
        /* one READ STATUS for the confirmations and the next load */
        const can_frame_t *t = K.may_send ? can_ring_peek(&txq) : NULL;
        if (t || M.loaded_mask) {
            uint8_t st = mcp_read_status(&M);
            can_frame_t done[3];
            int nd = mcp_tx_done(&M, st, done);    /* copied out: their buffers may be reloaded */
            uint64_t tnow = nd ? port_time_us64() : 0;
            if (t && mcp_tx_st(&M, st, t)) {       /* the next frame first: the bus waits for it */
                can_ring_drop(&txq);
                K.tx_loaded++;
            }
            for (int i = 0; i < nd; i++) {
                K.tx++;
                if (!K.tap_tx) continue;
                done[i].t_us = tnow;
                done[i].flags |= CAN_TXD;
                if (!can_ring_push_below(&rxq, &done[i], ECHO_LIMIT)) K.echo_drops++;
            }
        }
        uint32_t now = port_time_us();
        if ((int32_t)(now - next_status) >= 0) {
            next_status = now + STATUS_US;
#ifdef CAN_EXP_RXDIAG
            exp_status_pass = true;
#endif
            /* INT check (bring-up): the pin against the receive flags,
             * the pin read before and after, so an arrival in between
             * does not count */
            if (!M.has_held) {
                bool hi0 = port_pin_read(USBNIC_CAN_INT);
                bool waiting = mcp_rx_waiting(&M);
                bool hi1 = port_pin_read(USBNIC_CAN_INT);
                if (waiting && hi0 && hi1) K.int_missed++;
                if (!waiting && !hi0 && !hi1) K.int_stuck++;
            }
            mcp_status_t st;
            mcp_status(&M, &st);
            uint8_t p = (uint8_t)mcp_tx_pending(&M);
            K.seq++;
            __atomic_thread_fence(__ATOMIC_RELEASE);
            K.st = st;
            K.pending = p;
            __atomic_thread_fence(__ATOMIC_RELEASE);
            K.seq++;
        }
        K.loops++;
#ifdef CAN_EXP_RXDIAG
        uint32_t exp_now = port_time_us(), d = exp_now - exp_t;
        exp_t = exp_now;
        if (d > exp_pass_max) exp_pass_max = d;
        if (d > 200) exp_pass_n200++;
        if (!exp_status_pass) {
            if (d > exp_plain_max) exp_plain_max = d;
            if (d > 200) exp_plain_n200++;
        }
        exp_status_pass = false;
#endif
    }
    K.stopped = true;
    for (;;) {}                          /* core 0 resets this core */
}

static void status_snapshot(mcp_status_t *st, uint8_t *pending) {
    for (int i = 0; i < 4; i++) {
        uint32_t s0 = K.seq;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        *st = K.st;
        *pending = K.pending;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (!(s0 & 1) && K.seq == s0) return;
    }
}

/* ---- bus open / close (core 0) ---- */

static const char *bus_open(bus_mode_t mode, uint32_t bitrate, const char *by) {
    if (A.mode != BUS_CLOSED) return "the bus is already open: close it first";
    can_timing_t t;
    if (!can_timing_mcp2515(USBNIC_CAN_OSC_HZ, bitrate, &t)) return "no exact bit timing for this rate";
    A.controller_ok = mcp_reset(&M);
    if (!A.controller_ok) return "the CAN controller does not answer on SPI";
    static const mcp_mode_t mm[] = {MCP_MODE_CONFIG, MCP_MODE_NORMAL, MCP_MODE_LISTEN, MCP_MODE_LOOPBACK};
    if (!mcp_configure(&M, &t) || !mcp_set_mode(&M, mm[mode])) {
        mcp_set_mode(&M, MCP_MODE_CONFIG);
        return "the CAN controller did not take the configuration";
    }
    can_ring_init(&rxq);
    can_ring_init(&txq);
    memset((void *)&K, 0, sizeof K);
    K.may_send = mode == BUS_NORMAL || mode == BUS_LOOPBACK;
    K.tap_tx = V.on;
    V.echo_seen = 0;
    A.mode = mode;
    A.bitrate = bitrate;
    A.timing = t;
    A.opened_by = by;
    A.opens++;
    A.tx_stalled = false;
    A.last_loops = 0;
    A.loops_ms = A.tx_ms = port_time_ms();
    A.last_tx = 0;
    usbnic_set_busy(true);               /* before core 1 runs: no flash write from here on */
    if (!port_core1_start(core1_main)) {
        mcp_set_mode(&M, MCP_MODE_CONFIG);
        A.mode = BUS_CLOSED;
        usbnic_set_busy(false);
        return "the second core did not start";
    }
    LOG("can: bus open %s at %lu bit/s (%u TQ, sample point %u.%u %%, CNF %02x/%02x/%02x), by the %s",
        mode_name[mode], (unsigned long)bitrate, t.tq, t.sp_permille / 10, t.sp_permille % 10, t.cnf1, t.cnf2,
        t.cnf3, by);
    return NULL;
}

static void bus_close(const char *why) {
    if (A.mode == BUS_CLOSED) return;
    K.stop = true;
    for (uint32_t t0 = port_time_us(); !K.stopped && port_time_us() - t0 < 5000;) {}
    port_core1_stop();                   /* also if it did not answer (an SPI wedge) */
    cs(true);
    mcp_abort_tx(&M);
    mcp_set_mode(&M, MCP_MODE_CONFIG);   /* off the bus */
    mcp_status_t st;
    uint8_t p;
    status_snapshot(&st, &p);
    LOG("can: bus closed (%s): %lu received, %lu sent, %u not sent, overflow controller %lu ring %lu, TEC %u REC %u",
        why, (unsigned long)K.rx, (unsigned long)K.tx, (unsigned)(can_ring_count(&txq) + (K.tx_loaded - K.tx)),
        (unsigned long)st.rx_overflow, (unsigned long)rxq.full, st.tec, st.rec);
#ifdef CAN_EXP_RXDIAG
    LOG("can: exp rxdiag: RX0OVR %lu RX1OVR %lu, core 1 pass max %lu us (over 200 us %lu); without status read max %lu us (over 200 us %lu)",
        (unsigned long)M.ovr0, (unsigned long)M.ovr1, (unsigned long)exp_pass_max, (unsigned long)exp_pass_n200,
        (unsigned long)exp_plain_max, (unsigned long)exp_plain_n200);
    M.ovr0 = M.ovr1 = 0;
#endif
    A.mode = BUS_CLOSED;
    A.last_close = why;
    can_ring_init(&txq);
    usbnic_set_busy(false);              /* core 1 is stopped: flash may be written again */
}

/* ---- slcan (core 0) ---- */

static bool by_page(void) { return A.opened_by && !strcmp(A.opened_by, "page"); }

static bool reply(usbnic_tcp_conn_t *c, const char *s) {
    size_t n = strlen(s);
    return usbnic_tcp_send(c, s, n) == n;
}

static uint8_t status_flags(void) {
    mcp_status_t st;
    uint8_t p, f = S.flags;
    status_snapshot(&st, &p);
    if (st.eflg & MCP_EFLG_EWARN) f |= 0x04;
    if (st.eflg & (MCP_EFLG_RXEP | MCP_EFLG_TXEP)) f |= 0x20;
    if (st.eflg & MCP_EFLG_TXBO) f |= 0x80;
    return f;
}

/* one command; false if the connection was closed */
static bool exec(usbnic_tcp_conn_t *c, const char *line, size_t n) {
    slcan_cmd_t cmd;
    slcan_parse(line, n, &cmd);
    char buf[16];
    switch (cmd.kind) {
    case SLC_EMPTY: return reply(c, "\r"), true;
    case SLC_BITRATE:
        if (A.mode != BUS_CLOSED && !by_page()) return reply(c, "\a"), true;
        S.bitrate = cmd.bitrate;                   /* the page's bus: kept for slcan's O */
        if (A.mode == BUS_CLOSED) A.bitrate = cmd.bitrate;
        return reply(c, "\r"), true;
    case SLC_OPEN:
    case SLC_LISTEN: {
        bus_mode_t want = cmd.kind == SLC_OPEN ? BUS_NORMAL : BUS_LISTEN;
        uint32_t rate = S.bitrate ? S.bitrate : A.bitrate;
        const char *why = NULL;
        if (A.mode != BUS_CLOSED && by_page()) {   /* slcan wins */
            can_timing_t tm;
            if (A.mode == want && A.bitrate == rate) {
                A.opened_by = "slcan";
                LOG("can: slcan took the bus from the page (same mode and rate: not reopened)");
                return reply(c, "\r"), true;
            }
            if (!can_timing_mcp2515(USBNIC_CAN_OSC_HZ, rate, &tm)) why = "no exact bit timing for this rate";
            else bus_close("taken over by slcan");
        }
        if (!why) why = bus_open(want, rate, "slcan");
        if (why) LOG("can: slcan %c refused: %s", line[0], why);
        return reply(c, why ? "\a" : "\r"), true;
    }
    case SLC_CLOSE:
        bus_close("slcan C");
        return reply(c, "\r"), true;
    case SLC_TX:
        if (!K.may_send || A.mode == BUS_CLOSED) return reply(c, "\a"), true;
        if (!can_ring_push(&txq, &cmd.frame)) { S.flags |= 0x02; return reply(c, "\a"), true; }
        return reply(c, (cmd.frame.flags & CAN_EXT) ? "Z\r" : "z\r"), true;
    case SLC_VERSION: return reply(c, "V0101\r"), true;
    case SLC_SERIAL: {
        uint8_t id[8];
        port_unique_id(id);
        snprintf(buf, sizeof buf, "N%02X%02X\r", id[6], id[7]);
        return reply(c, buf), true;
    }
    case SLC_STATUS:
        snprintf(buf, sizeof buf, "F%02X\r", status_flags());
        S.flags = 0;
        return reply(c, buf), true;
    case SLC_TIMESTAMP:
        S.ts = cmd.on;
        return reply(c, "\r"), true;
    case SLC_UNSUPPORTED: return reply(c, "\a"), true;
    case SLC_BAD:
    default:
        A.malformed++;
        usbnic_tcp_close(c, "malformed slcan command");
        return false;
    }
}

static size_t sl_recv(usbnic_tcp_conn_t *c, const void *p, size_t len) {
    size_t done = 0;
    while (done < len) {
        if (usbnic_tcp_send_space(c) < 8) break;      /* room for any reply first */
        uint32_t queued = can_ring_count(&txq);
        if (A.mode != BUS_CLOSED && (queued >= CAN_RING_SIZE
                                     || (S.held && queued > CAN_RING_SIZE - SL_RESUME_ROOM))) {
            uint32_t now = port_time_ms(), loaded = K.tx_loaded;
            if (!S.held || loaded != S.held_loaded) {
                if (!S.held) A.tx_full_holds++;
                S.held = true;
                S.held_ms = now;
                S.held_loaded = loaded;
            }
            if (now - S.held_ms < SL_FULL_HOLD_MS) break;      /* resumed from task() */
        } else {
            S.held = false;
        }
        size_t used, n;
        const char *line;
        int r = slcan_feed(&S.lines, (const uint8_t *)p + done, len - done, &used, &line, &n);
        if (r < 0) {
            A.malformed++;
            usbnic_tcp_close(c, "slcan line too long");
            return done;
        }
        done += used;
        if (r == 1 && !exec(c, line, n)) return done;
    }
    return done;
}

static void sl_accept(usbnic_tcp_conn_t *c) {
    memset(&S, 0, sizeof S);
    S.c = c;
}

static void sl_closed(usbnic_tcp_conn_t *c, const char *why) {
    (void)c;
    S.c = NULL;
    if (A.mode != BUS_CLOSED && A.opened_by && !strcmp(A.opened_by, "slcan")) bus_close(why);
}

/* ---- the view (core 0) ---- */

static bool view_send(can_view_t *b) {
    if (usbnic_ws_send(V.ch, b->b, b->len) != b->len) return false;   /* writable() follows */
    V.batches++;
    can_view_reset(b);
    return true;
}

/* the waiting batch first, then the one being filled; that one, refused,
 * waits in turn (the other buffer is free then) */
static void view_flush(void) {
    if (VW) {
        if (!view_send(VW)) return;
        VW = NULL;
    }
    if (VB->count && !view_send(VB)) {
        VW = VB;
        VB = VB == &VBUF[0] ? &VBUF[1] : &VBUF[0];
    }
}

static void view_reset(void) {
    can_view_reset(&VBUF[0]);
    can_view_reset(&VBUF[1]);
    VB = &VBUF[0];
    VW = NULL;
}

/* a frame popped from rxq, for a watching page: in a batch, or (both
 * batches taken: the stream is not keeping up) counted as lost */
static void view_add(const can_frame_t *f) {
    if (!V.on) return;
    uint32_t now = port_time_ms();
    if (!can_view_add(VB, f, now)) {
        view_flush();
        if (!can_view_add(VB, f, now)) {
            V.drops++;
            V.flags |= CAN_VIEW_F_LOST;
            return;
        }
    }
    if (V.flags) { can_view_flag(VB, V.flags); V.flags = 0; }
    V.frames++;
}

static const char *error_state(const mcp_status_t *st);

static void view_status(void) {
    char b[400];
    json_t j;
    mcp_status_t st;
    uint8_t p;
    status_snapshot(&st, &p);
    bool open = A.mode != BUS_CLOSED;
    json_init(&j, b, sizeof b);
    json_obj(&j, NULL);
    json_str(&j, "type", "status");
    json_str(&j, "bus", mode_name[A.mode]);
    json_str(&j, "opened_by", open ? A.opened_by : NULL);
    json_u32(&j, "bitrate", A.bitrate);
    json_str(&j, "error_state", open ? error_state(&st) : NULL);
    json_u32(&j, "tec", st.tec);
    json_u32(&j, "rec", st.rec);
    json_u32(&j, "rx", K.rx);
    json_u32(&j, "tx", K.tx);
    json_u32(&j, "tx_loaded", K.tx_loaded);
    json_u32(&j, "view_frames", V.frames);
    json_u32(&j, "view_drops", V.drops);
    json_u32(&j, "echo_drops", K.echo_drops);
    json_u32(&j, "overflow_controller", st.rx_overflow);
    json_u32(&j, "overflow_ring", rxq.full);
    json_bool(&j, "slcan_connected", S.c != NULL);
    json_obj_end(&j);
    if (json_ok(&j) && usbnic_ws_send_text(V.ch, b, j.len) == j.len) V.status_sent++;
}

static void view_task(void) {
    if (!V.on) return;
    uint32_t now = port_time_ms();
    if (K.echo_drops != V.echo_seen) { V.echo_seen = K.echo_drops; V.flags |= CAN_VIEW_F_ECHO_LOST; }
    if (VW || (VB->count && now - VB->first_ms >= VIEW_BATCH_MS)) view_flush();
    if (now - V.status_ms >= VIEW_STATUS_MS) { V.status_ms = now; view_status(); }
}

static void view_subscribed(int ch) {
    (void)ch;
    view_reset();
    V.on = true;
    V.flags = 0;
    V.echo_seen = K.echo_drops;
    K.tap_tx = true;
    V.status_ms = port_time_ms();
    view_status();
}

static void view_unsubscribed(int ch, const char *why) {
    (void)ch; (void)why;
    V.on = false;
    K.tap_tx = false;
    view_reset();
}

static void view_writable(int ch) { (void)ch; view_flush(); }

static const usbnic_ws_ops_t view_ops = {
    .subscribed = view_subscribed, .writable = view_writable, .unsubscribed = view_unsubscribed,
};

/* Every frame popped from rxq goes to the view; received ones also to slcan
 * (then only as slcan takes them: its backpressure is unchanged) or, with no
 * client, count as no_client. TX echoes go to the view only, and the view
 * never holds a frame back (two batches of its own, then view_drops). */
static void deliver_rx(void) {
    const can_frame_t *f;
    char buf[1024];
    size_t space = 0, len = 0;
    if (S.c) {
        space = usbnic_tcp_send_space(S.c);
        if (space > sizeof buf) space = sizeof buf;
    }
    while ((f = can_ring_peek(&rxq))) {
        if (!(f->flags & CAN_TXD)) {
            if (S.c) {
                if (len + SLCAN_FRAME_MAX > space) break;
                len += slcan_format(f, S.ts, buf + len);
            } else {
                A.no_client++;
            }
        }
        view_add(f);
        can_ring_drop(&rxq);
    }
    if (len && usbnic_tcp_send(S.c, buf, len) != len) A.net_drops++;
}

static void sl_writable(usbnic_tcp_conn_t *c) {
    deliver_rx();
    usbnic_tcp_recv_resume(c);
}

static const usbnic_tcp_ops_t sl_ops = {
    .accept = sl_accept, .recv = sl_recv, .writable = sl_writable, .closed = sl_closed,
};

/* ---- actions ---- */

static int bus_start(const usbnic_job_t *job) {
    char m[12], b[10];
    if (usbnic_job_param(job, "mode", m, sizeof m) <= 0) { usbnic_action_why("mode=closed|listen|normal|loopback"); return 400; }
    bus_mode_t mode;
    if (!strcmp(m, "closed")) mode = BUS_CLOSED;
    else if (!strcmp(m, "listen")) mode = BUS_LISTEN;
    else if (!strcmp(m, "normal")) mode = BUS_NORMAL;
    else if (!strcmp(m, "loopback")) mode = BUS_LOOPBACK;
    else { usbnic_action_why("mode=closed|listen|normal|loopback"); return 400; }
    uint32_t rate = A.bitrate;
    int br = usbnic_job_param(job, "bitrate", b, sizeof b);
    if (br < 0) return 400;
    if (br > 0) {
        char *end;
        rate = (uint32_t)strtoul(b, &end, 10);
        can_timing_t t;
        if (*end || !can_timing_mcp2515(USBNIC_CAN_OSC_HZ, rate, &t)) {
            usbnic_action_why("no exact bit timing for this rate");
            return 400;
        }
    }
    if (A.mode != BUS_CLOSED && !by_page()) {
        usbnic_action_why("slcan opened the bus: close it there, or turn slcan off");   /* < 64 */
        return 409;
    }
    bus_close("changed from the page");
    if (mode == BUS_CLOSED) { usbnic_action_done(true, "bus closed"); return 0; }
    const char *why = bus_open(mode, rate, "page");
    if (why) { usbnic_action_why(why); return 409; }
    char msg[64];
    snprintf(msg, sizeof msg, "bus open: %s, %lu bit/s", mode_name[mode], (unsigned long)rate);
    usbnic_action_done(true, msg);
    return 0;
}

static const usbnic_action_t act_bus = {
    .id = "can.bus", .title = "Open or close the CAN bus (mode, bitrate)",
    .flags = USBNIC_ACT_WRITES_TARGET, .start = bus_start,
};

static int slcan_start(const usbnic_job_t *job) {
    char v[4];
    if (usbnic_job_param(job, "on", v, sizeof v) <= 0 || (strcmp(v, "0") && strcmp(v, "1"))) {
        usbnic_action_why("on=1 or on=0");
        return 400;
    }
    if (!usbnic_tcp_enable(sl_svc, v[0] == '1')) { usbnic_action_why("could not listen"); return 500; }
    usbnic_action_done(true, v[0] == '1' ? "slcan on TCP port 3333" : "slcan off");
    return 0;
}

static const usbnic_action_t act_slcan = {
    .id = "can.slcan", .title = "slcan service on TCP port 3333 (on=1/0)", .start = slcan_start,
};

/* ---- the app ---- */

static void can_early_init(void) {
#ifndef CAN_EXP_NO_CONTROLLER
    port_pin_output(USBNIC_CAN_CS, true);          /* deselected */
    port_pin_input(USBNIC_CAN_INT);
#endif
}

extern const usbnic_file_t can_files[];
extern const unsigned can_files_count;

static void can_init(void) {
    usbnic_http_static(can_files, can_files_count);
    M.bus.xfer = spi_xfer;
    M.bus.delay_us = spi_delay;
#ifdef CAN_EXP_NO_CONTROLLER
    /* experiment (bring-up): no pin, SPI or controller touched */
    LOG("can: EXPERIMENT: controller not touched (CAN_EXP_NO_CONTROLLER)");
#else
    if (!port_spi_init(USBNIC_CAN_SPI, CAN_SPI_HZ, USBNIC_CAN_SCK, USBNIC_CAN_MOSI, USBNIC_CAN_MISO))
        LOG("can: SPI%u pins %u/%u/%u refused", USBNIC_CAN_SPI, USBNIC_CAN_SCK, USBNIC_CAN_MOSI, USBNIC_CAN_MISO);
    A.controller_ok = mcp_reset(&M);               /* reset leaves it in configuration mode: off the bus */
#endif
    if (A.controller_ok)
        LOG("can: controller answers (configuration mode, bus closed)");
    else
        LOG("can: controller does not answer on SPI%u (SCK %u MOSI %u MISO %u CS %u): CANSTAT %02x (want 80), "
            "CNF1 %02x/%02x (want 55/aa)%s", USBNIC_CAN_SPI, USBNIC_CAN_SCK, USBNIC_CAN_MOSI, USBNIC_CAN_MISO,
            USBNIC_CAN_CS, M.probe[0], M.probe[1], M.probe[2],
            M.probe[0] == 0xFF ? ": nothing drives MISO (CS, MISO, power?)"
            : M.probe[0] == 0x00 ? ": MISO stays low (no clock at the controller, or MOSI/SCK?)" : "");
    usbnic_action_register(&act_bus);
    usbnic_action_register(&act_slcan);
    sl_svc = usbnic_tcp_service("slcan", SLCAN_PORT, &sl_ops);
    V.ch = usbnic_ws_channel("can.frames", &view_ops);
    view_reset();
}

static void can_task(void) {
    deliver_rx();
    view_task();
    /* input held for lack of reply space: the space may come back from the
     * heap reserve (no sent() callback then), so retry every pass */
    if (S.c) usbnic_tcp_recv_resume(S.c);
    if (A.mode == BUS_CLOSED) return;
    uint32_t now = port_time_ms(), loops = K.loops;
    if (loops != A.last_loops) { A.last_loops = loops; A.loops_ms = now; }
    else if (now - A.loops_ms > CORE1_STALL_MS) { bus_close("core 1 stopped looping"); return; }
    uint32_t tx = K.tx;
    uint8_t pending;
    mcp_status_t st;
    status_snapshot(&st, &pending);
    bool waiting = can_ring_count(&txq) || pending;
    if (tx != A.last_tx || !waiting) { A.last_tx = tx; A.tx_ms = now; A.tx_stalled = false; }
    else if (now - A.tx_ms > TX_STALL_MS && !A.tx_stalled) {
        A.tx_stalled = true;
        LOG("can: frames to send, none sent for 1 s (no other node acknowledging? TEC %u)", st.tec);
    }
}

static void can_on_net(usbnic_net_state_t s) {
    if (s < USBNIC_NET_LINK_UP) bus_close("USB link down");
}

static void can_shutdown(void) {
    bus_close("shutdown");                         /* stops core 1: flash may be written */
    usbnic_tcp_enable(sl_svc, false);
    port_spi_deinit(USBNIC_CAN_SPI);
    port_pin_output(USBNIC_CAN_CS, true);
}

static const char *error_state(const mcp_status_t *st) {
    if (st->eflg & MCP_EFLG_TXBO) return "bus-off";
    if (st->eflg & (MCP_EFLG_TXEP | MCP_EFLG_RXEP)) return "error-passive";
    if (st->eflg & MCP_EFLG_EWARN) return "warning";
    return "error-active";
}

static void can_info(json_t *j) {
    mcp_status_t st;
    uint8_t pending;
    status_snapshot(&st, &pending);
    bool open = A.mode != BUS_CLOSED;
    json_str(j, "bus", mode_name[A.mode]);
    json_str(j, "opened_by", open ? A.opened_by : NULL);
    json_str(j, "last_close", A.last_close);
    json_u32(j, "bitrate", A.bitrate);
    json_u32(j, "osc_hz", USBNIC_CAN_OSC_HZ);
    json_bool(j, "controller_ok", A.controller_ok);
    char pr[8];
    snprintf(pr, sizeof pr, "%02x%02x%02x", M.probe[0], M.probe[1], M.probe[2]);
    json_str(j, "controller_probe", pr);          /* CANSTAT, CNF1 after 55, after aa: 8055aa */
    json_u32(j, "int_missed", K.int_missed);      /* both stay 0 with INT on the right pin */
    json_u32(j, "int_stuck", K.int_stuck);
    json_bool(j, "slcan_on", usbnic_tcp_enabled(sl_svc));
    json_bool(j, "slcan_connected", S.c != NULL);
    json_u32(j, "slcan_port", SLCAN_PORT);
    json_bool(j, "slcan_timestamps", S.c && S.ts);
    json_u32(j, "rx", K.rx);
    json_u32(j, "tx", K.tx);                      /* confirmed sent by the controller */
    json_u32(j, "tx_loaded", K.tx_loaded);        /* loaded into a TX buffer: tx_loaded - tx sit in the controller */
    json_u32(j, "echo_drops", K.echo_drops);      /* TX echoes for the view not pushed (ring at 3/4) */
    json_bool(j, "view_subscribed", V.on);
    json_u32(j, "view_frames", V.frames);
    json_u32(j, "view_drops", V.drops);           /* frames the view lost (the stream had no room) */
    json_u32(j, "view_batches", V.batches);
    json_u32(j, "tx_queued", can_ring_count(&txq) + (open ? pending : 0));
    json_bool(j, "tx_stalled", open && A.tx_stalled);
    json_u32(j, "overflow_controller", st.rx_overflow);
    json_u32(j, "overflow_ring", rxq.full);
    json_u32(j, "rx_ring_max", rxq.max_used);
    json_u32(j, "overflow_network", A.net_drops);
    json_u32(j, "no_client", A.no_client);
    json_u32(j, "malformed", A.malformed);
    json_u32(j, "tx_full_holds", A.tx_full_holds);   /* input waited for the TX queue */
    json_str(j, "error_state", open ? error_state(&st) : NULL);
    json_u32(j, "tec", st.tec);
    json_u32(j, "rec", st.rec);
    json_u32(j, "opens", A.opens);
    if (open) {
        json_u32(j, "tq", A.timing.tq);
        json_u32(j, "sample_point_permille", A.timing.sp_permille);
    }
}

const usbnic_app_t usbnic_app = {
    .name = "can",
    .early_init = can_early_init,
    .init = can_init,
    .task = can_task,
    .on_net = can_on_net,
    .shutdown = can_shutdown,
    .info_json = can_info,
};
