/* SPDX-License-Identifier: Apache-2.0 */
#include "mcp2515.h"

#include <string.h>

static void xfer(mcp_t *m, const uint8_t *tx, uint8_t *rx, size_t n) { m->bus.xfer(m->bus.ctx, tx, rx, n); }

static uint8_t rd(mcp_t *m, uint8_t a) {
    uint8_t tx[3] = {MCP_READ, a, 0}, rx[3];
    xfer(m, tx, rx, 3);
    return rx[2];
}

static void wr(mcp_t *m, uint8_t a, uint8_t v) {
    uint8_t tx[3] = {MCP_WRITE, a, v};
    xfer(m, tx, NULL, 3);
}

static void bitmod(mcp_t *m, uint8_t a, uint8_t mask, uint8_t v) {
    uint8_t tx[4] = {MCP_BITMOD, a, mask, v};
    xfer(m, tx, NULL, 4);
}

uint8_t mcp_read_status(mcp_t *m) {
    uint8_t tx[2] = {MCP_READ_STATUS, 0}, rx[2];
    xfer(m, tx, rx, 2);
    return rx[1];
}

bool mcp_reset(mcp_t *m) {
    uint8_t c = MCP_RESET;
    xfer(m, &c, NULL, 1);
    m->bus.delay_us(m->bus.ctx, 200);          /* oscillator start-up after reset (128 OSC cycles + margin) */
    memset(m->prio, 0, sizeof m->prio);
    m->loaded_mask = 0;
    m->has_held = false;
    m->probe[0] = rd(m, MCP_CANSTAT);
    wr(m, MCP_CNF1, 0x55);
    m->probe[1] = rd(m, MCP_CNF1);
    wr(m, MCP_CNF1, 0xAA);
    m->probe[2] = rd(m, MCP_CNF1);
    wr(m, MCP_CNF1, 0);
    return (m->probe[0] & 0xE0) == 0x80 && m->probe[1] == 0x55 && m->probe[2] == 0xAA;
}

bool mcp_configure(mcp_t *m, const can_timing_t *t) {
    if (mcp_mode(m) != MCP_MODE_CONFIG) return false;
    uint8_t tx[5] = {MCP_WRITE, MCP_CNF3, t->cnf3, t->cnf2, t->cnf1};   /* CNF3, CNF2, CNF1 are consecutive */
    xfer(m, tx, NULL, sizeof tx);
    wr(m, MCP_RXB0CTRL, 0x64);                 /* RXM = 11 (any frame), BUKT rollover */
    wr(m, MCP_RXB1CTRL, 0x60);                 /* RXM = 11 */
    wr(m, MCP_CANINTE, 0x03);                  /* RX0IE, RX1IE: INT low while a frame waits */
    wr(m, MCP_CANINTF, 0x00);
    bitmod(m, MCP_EFLG, MCP_EFLG_RX0OVR | MCP_EFLG_RX1OVR, 0);
    return rd(m, MCP_CNF1) == t->cnf1 && rd(m, MCP_CNF2) == t->cnf2 && rd(m, MCP_CNF3) == t->cnf3;
}

mcp_mode_t mcp_mode(mcp_t *m) { return (mcp_mode_t)(rd(m, MCP_CANSTAT) >> 5); }

bool mcp_set_mode(mcp_t *m, mcp_mode_t mode) {
    wr(m, MCP_CANCTRL, (uint8_t)(mode << 5));  /* CLKOUT off, one-shot off, ABAT 0 */
    for (int i = 0; i < 100; i++) {
        if (mcp_mode(m) == mode) return true;
        m->bus.delay_us(m->bus.ctx, 100);
    }
    return false;
}

void mcp_abort_tx(mcp_t *m) {
    uint8_t ctrl = rd(m, MCP_CANCTRL);
    wr(m, MCP_CANCTRL, ctrl | 0x10);           /* ABAT */
    for (int i = 0; i < 100 && (mcp_read_status(m) & 0x54); i++) m->bus.delay_us(m->bus.ctx, 100);
    wr(m, MCP_CANCTRL, ctrl & (uint8_t)~0x10);
    m->loaded_mask = 0;                        /* aborted, not sent */
}

static void decode(const uint8_t *b, can_frame_t *f) {
    uint32_t sid = (uint32_t)b[0] << 3 | b[1] >> 5;
    memset(f, 0, sizeof *f);
    if (b[1] & 0x08) {                         /* IDE */
        f->flags = CAN_EXT;
        f->id = sid << 18 | (uint32_t)(b[1] & 3) << 16 | (uint32_t)b[2] << 8 | b[3];
        if (b[4] & 0x40) f->flags |= CAN_RTR;
    } else {
        f->id = sid;
        if (b[1] & 0x10) f->flags = CAN_RTR;   /* SRR */
    }
    uint8_t dlc = b[4] & 0x0F;
    f->dlc = dlc > 8 ? 8 : dlc;
    if (!(f->flags & CAN_RTR)) memcpy(f->data, b + 5, f->dlc);
}

static void read_rxb(mcp_t *m, int b, can_frame_t *f) {
    uint8_t tx[14] = {b ? MCP_READ_RXB1 : MCP_READ_RXB0}, rx[14];
    xfer(m, tx, rx, sizeof tx);                /* raising CS clears RXnIF */
    decode(rx + 1, f);
}

bool mcp_rx(mcp_t *m, can_frame_t *f) {
    if (m->has_held) {
        *f = m->held;
        m->has_held = false;
        return true;
    }
    uint8_t st = mcp_read_status(m);
    if (st & 0x01) {
        read_rxb(m, 0, f);
        /* a frame in RXB1 now arrived while RXB0 still held f: it is next,
         * before anything that lands in the emptied RXB0 */
        if ((st & 0x02) || (mcp_read_status(m) & 0x02)) {
            read_rxb(m, 1, &m->held);
            m->has_held = true;
        }
        return true;
    }
    if (st & 0x02) {
        read_rxb(m, 1, f);
        return true;
    }
    return false;
}

bool mcp_rx_waiting(mcp_t *m) { return mcp_read_status(m) & 0x03; }

unsigned mcp_tx_pending(mcp_t *m) {
    uint8_t st = mcp_read_status(m);
    return !!(st & 0x04) + !!(st & 0x10) + !!(st & 0x40);
}

static const uint8_t req[3] = {0x04, 0x10, 0x40};   /* TXREQ of TXB0..2 in READ STATUS */

int mcp_tx_done(mcp_t *m, uint8_t st, can_frame_t out[3]) {
    int n = 0;
    uint8_t b[3];
    for (int i = 0; i < 3; i++)
        if ((m->loaded_mask & (1u << i)) && !(st & req[i])) b[n++] = (uint8_t)i;
    for (int i = 1; i < n; i++)                /* oldest load first (at most 3) */
        for (int k = i; k > 0 && (int8_t)(m->load_seq[b[k]] - m->load_seq[b[k - 1]]) < 0; k--) {
            uint8_t x = b[k]; b[k] = b[k - 1]; b[k - 1] = x;
        }
    for (int i = 0; i < n; i++) {
        out[i] = m->loaded[b[i]];
        m->loaded_mask &= (uint8_t)~(1u << b[i]);
    }
    return n;
}

bool mcp_tx(mcp_t *m, const can_frame_t *f) { return mcp_tx_st(m, mcp_read_status(m), f); }

bool mcp_tx_st(mcp_t *m, uint8_t st, const can_frame_t *f) {
    int lowest = 4, freeb = -1;
    for (int i = 0; i < 3; i++) {
        if (st & req[i]) { if (m->prio[i] < lowest) lowest = m->prio[i]; }
        else if (freeb < 0) freeb = i;
    }
    if (freeb < 0 || lowest == 0) return false;
    uint8_t p = (uint8_t)(lowest - 1);         /* 3 when none is pending */
    uint8_t b[16] = {MCP_WRITE, (uint8_t)(MCP_TXB0CTRL + 0x10 * freeb), p};
    if (f->flags & CAN_EXT) {
        b[3] = (uint8_t)(f->id >> 21);
        b[4] = (uint8_t)(((f->id >> 18) & 7) << 5 | 0x08 | ((f->id >> 16) & 3));
        b[5] = (uint8_t)(f->id >> 8);
        b[6] = (uint8_t)f->id;
    } else {
        b[3] = (uint8_t)(f->id >> 3);
        b[4] = (uint8_t)((f->id & 7) << 5);
    }
    uint8_t dlc = f->dlc > 8 ? 8 : f->dlc;
    b[7] = (uint8_t)(dlc | ((f->flags & CAN_RTR) ? 0x40 : 0));
    if (!(f->flags & CAN_RTR)) memcpy(b + 8, f->data, dlc);
    xfer(m, b, NULL, 8 + ((f->flags & CAN_RTR) ? 0 : dlc));   /* TXBnCTRL (TXREQ 0) .. data */
    m->prio[freeb] = p;
    m->loaded[freeb] = *f;
    m->loaded_mask |= (uint8_t)(1u << freeb);
    m->load_seq[freeb] = m->next_seq++;
    uint8_t rts = (uint8_t)(MCP_RTS | (1u << freeb));
    xfer(m, &rts, NULL, 1);
    return true;
}

void mcp_status(mcp_t *m, mcp_status_t *s) {
    uint8_t tx[4] = {MCP_READ, MCP_TEC, 0, 0}, rx[4];
    xfer(m, tx, rx, 4);
    s->tec = rx[2];
    s->rec = rx[3];
    s->eflg = rd(m, MCP_EFLG);
    if (s->eflg & (MCP_EFLG_RX0OVR | MCP_EFLG_RX1OVR)) {
        m->rx_overflow += !!(s->eflg & MCP_EFLG_RX0OVR) + !!(s->eflg & MCP_EFLG_RX1OVR);
#ifdef CAN_EXP_RXDIAG
        m->ovr0 += !!(s->eflg & MCP_EFLG_RX0OVR);
        m->ovr1 += !!(s->eflg & MCP_EFLG_RX1OVR);
#endif
        bitmod(m, MCP_EFLG, MCP_EFLG_RX0OVR | MCP_EFLG_RX1OVR, 0);
    }
    s->rx_overflow = m->rx_overflow;
}
