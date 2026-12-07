/* SPDX-License-Identifier: Apache-2.0 */
/* apps/can/mcp2515.c against a register model (fake_mcp2515.c): presence,
 * configuration, modes, frame encoding both ways, receive order with
 * frames arriving between any two SPI transactions, transmit order under
 * the TXP rule while frames stay pending, transmit confirmations (once,
 * in bus order, never before the frame went, never for an abort), overflow
 * counting, abort. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fake_mcp2515.h"
#include "mcp2515.h"
#include "utest.h"

static fake_mcp_t F;
static mcp_t M;

static void setup(void) {
    fake_init(&F);
    memset(&M, 0, sizeof M);
    M.bus.xfer = fake_xfer;
    M.bus.delay_us = fake_delay;
    M.bus.ctx = &F;
}

static void open_mode(mcp_mode_t mode) {
    can_timing_t t;
    CHECK(can_timing_mcp2515(16000000, 500000, &t));
    CHECK(mcp_reset(&M));
    CHECK(mcp_configure(&M, &t));
    CHECK(mcp_set_mode(&M, mode));
}

static can_frame_t seqframe(uint32_t i) {
    can_frame_t f = {0};
    f.flags = (uint8_t)((i % 5 == 0) ? CAN_EXT : 0);
    f.id = (f.flags & CAN_EXT) ? (0x1ABCDE00u | (i & 0xFF)) : (i & 0x7FF);
    f.dlc = 4 + (uint8_t)(i % 5);
    memcpy(f.data, &i, 4);
    return f;
}

static uint32_t seq(const can_frame_t *f) { uint32_t i; memcpy(&i, f->data, 4); return i; }

/* frames arrive at random between transactions */
static uint32_t inj_next, inj_lost, inj_upto;
static unsigned inj_permille;
static void rx_noise(fake_mcp_t *f) {
    if (inj_next < inj_upto && (unsigned)(rand() % 1000) < inj_permille) {
        can_frame_t fr = seqframe(inj_next++);
        if (!fake_inject(f, &fr)) inj_lost++;
    }
}

/* the controller sends at random between transactions */
static unsigned tx_permille;
static void tx_noise(fake_mcp_t *f) {
    if ((unsigned)(rand() % 1000) < tx_permille) fake_send_one(f);
}

int main(void) {
    srand(12345);

    /* no chip: refused */
    setup();
    F.absent = true;
    CHECK(!mcp_reset(&M));
    CHECK(M.probe[0] == 0xFF && M.probe[1] == 0xFF && M.probe[2] == 0xFF);   /* MISO pulled high */

    /* configuration */
    setup();
    can_timing_t t;
    CHECK(can_timing_mcp2515(16000000, 250000, &t));
    CHECK(mcp_reset(&M));
    CHECK(M.probe[0] == 0x80 && M.probe[1] == 0x55 && M.probe[2] == 0xAA);
    CHECK_EQ_INT(F.reg[MCP_CNF1], 0);
    CHECK_EQ_INT(mcp_mode(&M), MCP_MODE_CONFIG);
    CHECK(mcp_configure(&M, &t));
    CHECK_EQ_INT(F.reg[MCP_CNF1], 0x01);
    CHECK_EQ_INT(F.reg[MCP_CNF2], 0xBC);
    CHECK_EQ_INT(F.reg[MCP_CNF3], 0x01);
    CHECK_EQ_INT(F.reg[MCP_RXB0CTRL], 0x64);
    CHECK_EQ_INT(F.reg[MCP_RXB1CTRL], 0x60);
    CHECK_EQ_INT(F.reg[MCP_CANINTE], 0x03);
    CHECK(mcp_set_mode(&M, MCP_MODE_LISTEN));
    CHECK_EQ_INT(fake_mode(&F), MCP_MODE_LISTEN);
    CHECK(!mcp_configure(&M, &t));                  /* only in configuration mode */
    CHECK(mcp_set_mode(&M, MCP_MODE_CONFIG));

    /* loopback: every kind of frame comes back unchanged */
    setup();
    open_mode(MCP_MODE_LOOPBACK);
    for (uint32_t i = 0; i < 300; i++) {
        can_frame_t a = {0}, b;
        a.flags = (uint8_t)(i & 3);
        a.id = (a.flags & CAN_EXT) ? (i * 2654435761u) & 0x1FFFFFFF : (i * 40503u) & 0x7FF;
        if (i == 7) a.id = 0x7FF;
        if (i == 9) a.id = 0x1FFFFFFF;
        a.dlc = (uint8_t)(i % 9);
        for (unsigned k = 0; k < a.dlc && !(a.flags & CAN_RTR); k++) a.data[k] = (uint8_t)(i + k * 31);
        CHECK(mcp_tx(&M, &a));
        can_frame_t c3[3];
        CHECK_EQ_INT(mcp_tx_done(&M, mcp_read_status(&M), c3), 0);
        CHECK(fake_send_one(&F));
        CHECK_EQ_INT(mcp_tx_done(&M, mcp_read_status(&M), c3), 1);   /* loopback confirms too */
        CHECK(c3[0].id == a.id && c3[0].flags == a.flags && c3[0].dlc == a.dlc && !memcmp(c3[0].data, a.data, 8));
        CHECK(mcp_rx(&M, &b));
        CHECK(b.id == a.id && b.flags == a.flags && b.dlc == a.dlc && !memcmp(b.data, a.data, 8));
        CHECK(!mcp_rx(&M, &b));
    }

    /* listen-only: nothing is sent */
    setup();
    open_mode(MCP_MODE_LISTEN);
    can_frame_t one = seqframe(1);
    CHECK(mcp_tx(&M, &one));
    CHECK(!fake_send_one(&F));
    CHECK_EQ_INT(mcp_tx_pending(&M), 1);
    can_frame_t dn[3];
    CHECK_EQ_INT(mcp_tx_done(&M, mcp_read_status(&M), dn), 0);   /* pending: not confirmed */
    mcp_abort_tx(&M);                               /* closing the bus aborts it */
    CHECK_EQ_INT(mcp_tx_pending(&M), 0);
    CHECK_EQ_INT(mcp_tx_done(&M, mcp_read_status(&M), dn), 0);   /* aborted is not sent */
    CHECK(!(F.reg[MCP_CANCTRL] & 0x10));            /* ABAT cleared again */

    /* receive order: frames arrive between any two transactions; the
     * reader is slower or faster than the bus at random */
    for (unsigned rate = 50; rate <= 900; rate += 170) {
        setup();
        open_mode(MCP_MODE_NORMAL);
        inj_next = inj_lost = 0;
        inj_upto = 20000;
        inj_permille = rate;
        F.on_xfer = rx_noise;
        uint32_t last = 0, got = 0, order_bad = 0, gaps = 0;
        bool first = true;
        mcp_status_t st;
        unsigned idle = 0;
        while (idle < 50) {
            can_frame_t f;
            if (mcp_rx(&M, &f)) {
                uint32_t s = seq(&f);
                if (!first && s <= last) order_bad++;
                if (!first && s != last + 1) gaps++;
                first = false;
                last = s;
                got++;
                idle = 0;
            } else if (inj_next >= inj_upto) {
                idle++;
            }
            if (rand() % 8 == 0) mcp_status(&M, &st);   /* the reader also polls the error state */
        }
        F.on_xfer = NULL;
        mcp_status(&M, &st);
        CHECK_EQ_INT(order_bad, 0);
        CHECK_EQ_INT(got + inj_lost, inj_upto);
        if (inj_lost) CHECK(st.rx_overflow > 0); else CHECK_EQ_INT(st.rx_overflow, 0);
        if (gaps > inj_lost) fprintf(stderr, "rate %u: got %u lost %u gaps %u\n", rate, got, inj_lost, gaps);
        CHECK(gaps <= inj_lost);
    }

    /* transmit order: the controller sends at random moments, frames stay
     * pending for long stretches; the order on the bus is the order loaded */
    for (unsigned rate = 20; rate <= 800; rate += 260) {
        setup();
        open_mode(MCP_MODE_NORMAL);
        F.on_xfer = tx_noise;
        tx_permille = rate;
        uint32_t next = 0, stalls = 0, conf = 0, conf_bad = 0, early = 0;
        can_frame_t done[3];
        while (next < 3000) {
            can_frame_t f = seqframe(next);
            /* one status for the confirmations and the load, as core 1 does */
            uint8_t st = mcp_read_status(&M);
            int n = mcp_tx_done(&M, st, done);
            for (int i = 0; i < n; i++) {
                if (seq(&done[i]) != conf) conf_bad++;
                if ((int)conf >= F.nsent) early++;       /* confirmed before the bus had it */
                conf++;
            }
            if (mcp_tx_st(&M, st, &f)) next++;
            else stalls++;
        }
        F.on_xfer = NULL;
        while (fake_send_one(&F)) {}
        int n = mcp_tx_done(&M, mcp_read_status(&M), done);
        for (int i = 0; i < n; i++) { if (seq(&done[i]) != conf) conf_bad++; conf++; }
        CHECK_EQ_INT(conf, 3000);                       /* every frame confirmed once, */
        CHECK_EQ_INT(conf_bad, 0);                      /* in bus order, */
        CHECK_EQ_INT(early, 0);                         /* never before it went */
        CHECK_EQ_INT(M.loaded_mask, 0);
        CHECK_EQ_INT(F.nsent, 3000);
        uint32_t bad = 0;
        for (int i = 0; i < F.nsent; i++) if (seq(&F.sent[i]) != (uint32_t)i) bad++;
        CHECK_EQ_INT(bad, 0);
        CHECK(stalls > 0);
    }

    /* the priority corner: TXB0 stays pending (no acknowledgement), others
     * go. After the priorities run down to 0 the driver waits, even with
     * two buffers free, until the oldest frame has gone. */
    setup();
    open_mode(MCP_MODE_NORMAL);
    can_frame_t a = seqframe(0), b = seqframe(1), c = seqframe(2), d = seqframe(3);
    CHECK(mcp_tx(&M, &a));                          /* TXB0, priority 3 */
    CHECK(mcp_tx(&M, &b));                          /* TXB1, 2 */
    CHECK(mcp_tx(&M, &c));                          /* TXB2, 1 */
    CHECK_EQ_INT(F.reg[0x30] & 3, 3);
    CHECK_EQ_INT(F.reg[0x40] & 3, 2);
    CHECK_EQ_INT(F.reg[0x50] & 3, 1);
    CHECK(!mcp_tx(&M, &d));                         /* all three busy */
    /* a and b go; c (priority 1) stays: d gets 0 */
    CHECK(fake_send_one(&F));
    CHECK(fake_send_one(&F));
    can_frame_t cd[3];
    CHECK_EQ_INT(mcp_tx_done(&M, mcp_read_status(&M), cd), 2);    /* a, b together: oldest first */
    CHECK(seq(&cd[0]) == 0 && seq(&cd[1]) == 1);
    CHECK_EQ_INT(mcp_tx_done(&M, mcp_read_status(&M), cd), 0);    /* reported once */
    CHECK(mcp_tx(&M, &d));
    CHECK_EQ_INT(mcp_tx_pending(&M), 2);
    can_frame_t e = seqframe(4);
    CHECK(!mcp_tx(&M, &e));                         /* priority 0 pending: wait, a buffer is free */
    CHECK(fake_send_one(&F));                       /* c */
    CHECK(!mcp_tx(&M, &e));                         /* d (0) still pending */
    CHECK(fake_send_one(&F));                       /* d */
    CHECK_EQ_INT(mcp_tx_done(&M, mcp_read_status(&M), cd), 2);    /* c (TXB2), then d (TXB0) */
    CHECK(seq(&cd[0]) == 2 && seq(&cd[1]) == 3);
    CHECK(mcp_tx(&M, &e));                          /* nothing pending: back to 3 */
    CHECK(fake_send_one(&F));
    CHECK_EQ_INT(F.nsent, 5);
    for (int i = 0; i < 5; i++) CHECK_EQ_INT(seq(&F.sent[i]), i);

    /* overflow: a reader that stops loses frames and counts it */
    setup();
    open_mode(MCP_MODE_NORMAL);
    for (uint32_t i = 0; i < 5; i++) { can_frame_t fr = seqframe(i); fake_inject(&F, &fr); }
    mcp_status_t st;
    mcp_status(&M, &st);
    CHECK(st.rx_overflow >= 1);
    CHECK(!(F.reg[MCP_EFLG] & (MCP_EFLG_RX0OVR | MCP_EFLG_RX1OVR)));   /* cleared */
    can_frame_t g;
    CHECK(mcp_rx(&M, &g) && seq(&g) == 0);
    CHECK(mcp_rx(&M, &g) && seq(&g) == 1);
    CHECK(!mcp_rx(&M, &g));
    CHECK(!mcp_rx_waiting(&M));
    can_frame_t w = seqframe(9);
    fake_inject(&F, &w);
    CHECK(mcp_rx_waiting(&M));
    F.reg[MCP_TEC] = 130;
    F.reg[MCP_EFLG] = MCP_EFLG_TXEP | MCP_EFLG_EWARN;
    mcp_status(&M, &st);
    CHECK(st.tec == 130 && (st.eflg & MCP_EFLG_TXEP));
    UTEST_MAIN_END();
}
