/* SPDX-License-Identifier: Apache-2.0 */
#include "fake_mcp2515.h"

#include <string.h>

#define CANSTAT 0x0E
#define CANCTRL 0x0F
#define CANINTF 0x2C
#define EFLG    0x2D

static void reset(fake_mcp_t *f) {
    memset(f->reg, 0, sizeof f->reg);
    f->reg[CANCTRL] = 0x87;
    f->reg[CANSTAT] = 0x80;
}

void fake_init(fake_mcp_t *f) {
    memset(f, 0, sizeof *f);
    reset(f);
}

void fake_delay(void *ctx, uint32_t us) { (void)ctx; (void)us; }

unsigned fake_mode(fake_mcp_t *f) { return f->reg[CANSTAT] >> 5; }

static uint8_t *reg(fake_mcp_t *f, unsigned a) {
    a &= 0x7F;
    if ((a & 0x0F) == 0x0E) a = CANSTAT;              /* mirrored in every row */
    if ((a & 0x0F) == 0x0F) a = CANCTRL;
    return &f->reg[a];
}

static void abort_all(fake_mcp_t *f) {
    for (int i = 0; i < 3; i++) {
        uint8_t *c = &f->reg[0x30 + 0x10 * i];
        if (*c & 0x08) *c = (uint8_t)((*c & ~0x08) | 0x40);  /* TXREQ off, ABTF */
    }
}

static void write_reg(fake_mcp_t *f, unsigned a, uint8_t v) {
    uint8_t *r = reg(f, a);
    bool config = fake_mode(f) == 4;
    if (r == &f->reg[CANSTAT]) return;                 /* read-only */
    if (r == &f->reg[CANCTRL]) {
        *r = v;
        f->reg[CANSTAT] = (uint8_t)((f->reg[CANSTAT] & 0x1F) | (v & 0xE0));  /* the mode follows at once */
        if (v & 0x10) abort_all(f);
        return;
    }
    if ((a == 0x28 || a == 0x29 || a == 0x2A || a == 0x60 || a == 0x70) && !config) return;  /* config mode only */
    *r = v;
}

static uint8_t status(fake_mcp_t *f) {
    uint8_t i = f->reg[CANINTF];
    return (uint8_t)((i & 1) | (i & 2) | ((f->reg[0x30] & 8) ? 0x04 : 0) | ((i & 0x04) ? 0x08 : 0) |
                     ((f->reg[0x40] & 8) ? 0x10 : 0) | ((i & 0x08) ? 0x20 : 0) | ((f->reg[0x50] & 8) ? 0x40 : 0) |
                     ((i & 0x10) ? 0x80 : 0));
}

void fake_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t n) {
    fake_mcp_t *f = ctx;
    f->xfers++;
    if (f->on_xfer) f->on_xfer(f);
    if (rx) memset(rx, f->absent ? 0xFF : 0, n);
    if (f->absent || n == 0) return;
    uint8_t op = tx[0];
    if (op == 0xC0) { reset(f); return; }
    if (op == 0x03 && n >= 2) {
        for (size_t i = 2; i < n; i++) if (rx) rx[i] = *reg(f, tx[1] + (unsigned)(i - 2));
        return;
    }
    if (op == 0x02 && n >= 2) {
        for (size_t i = 2; i < n; i++) write_reg(f, tx[1] + (unsigned)(i - 2), tx[i]);
        return;
    }
    if (op == 0x05 && n == 4) {
        uint8_t *r = reg(f, tx[1]);
        write_reg(f, tx[1], (uint8_t)((*r & ~tx[2]) | (tx[3] & tx[2])));
        return;
    }
    if (op == 0xA0) {
        for (size_t i = 1; i < n; i++) if (rx) rx[i] = status(f);
        return;
    }
    if ((op & 0xF9) == 0x90) {                          /* READ RX BUFFER */
        unsigned b = (op >> 2) & 1, start = (op & 2) ? 5 : 0;
        for (size_t i = 1; i < n; i++) if (rx) rx[i] = f->reg[0x61 + 0x10 * b + start + (unsigned)(i - 1)];
        f->reg[CANINTF] &= (uint8_t)~(1u << b);         /* cleared when CS rises */
        return;
    }
    if ((op & 0xF8) == 0x80) {                          /* RTS */
        for (int i = 0; i < 3; i++) if (op & (1 << i)) f->reg[0x30 + 0x10 * i] |= 0x08;
        return;
    }
}

/* the data sheet's register layout for a frame */
static void encode(const can_frame_t *fr, uint8_t *b) {
    memset(b, 0, 13);
    if (fr->flags & CAN_EXT) {
        uint32_t sid = fr->id >> 18;
        b[0] = (uint8_t)(sid >> 3);
        b[1] = (uint8_t)((sid & 7) << 5 | 0x08 | ((fr->id >> 16) & 3));
        b[2] = (uint8_t)(fr->id >> 8);
        b[3] = (uint8_t)fr->id;
        b[4] = (uint8_t)(fr->dlc | ((fr->flags & CAN_RTR) ? 0x40 : 0));
    } else {
        b[0] = (uint8_t)(fr->id >> 3);
        b[1] = (uint8_t)((fr->id & 7) << 5 | ((fr->flags & CAN_RTR) ? 0x10 : 0));   /* SRR */
        b[4] = fr->dlc;
    }
    if (!(fr->flags & CAN_RTR)) memcpy(b + 5, fr->data, fr->dlc);
}

static void decode_tx(const uint8_t *b, can_frame_t *fr) {
    memset(fr, 0, sizeof *fr);
    uint32_t sid = (uint32_t)b[0] << 3 | b[1] >> 5;
    if (b[1] & 0x08) {
        fr->flags = CAN_EXT;
        fr->id = sid << 18 | (uint32_t)(b[1] & 3) << 16 | (uint32_t)b[2] << 8 | b[3];
    } else {
        fr->id = sid;
    }
    if (b[4] & 0x40) fr->flags |= CAN_RTR;
    fr->dlc = b[4] & 0x0F;
    if (!(fr->flags & CAN_RTR)) memcpy(fr->data, b + 5, fr->dlc > 8 ? 8 : fr->dlc);
}

bool fake_inject(fake_mcp_t *f, const can_frame_t *fr) {
    unsigned m = fake_mode(f);
    if (m == 4 || m == 1) return false;                 /* config, sleep: not receiving */
    uint8_t *intf = &f->reg[CANINTF];
    int b;
    if (!(*intf & 1)) b = 0;
    else if ((f->reg[0x60] & 0x04) && !(*intf & 2)) b = 1;
    else { f->reg[EFLG] |= (f->reg[0x60] & 0x04) ? 0x80 : 0x40; return false; }
    encode(fr, &f->reg[0x61 + 0x10 * b]);
    *intf |= (uint8_t)(1u << b);
    return true;
}

bool fake_send_one(fake_mcp_t *f) {
    unsigned m = fake_mode(f);
    if (m != 0 && m != 2) return false;                 /* only normal and loopback send */
    int best = -1;
    for (int i = 0; i < 3; i++) {
        uint8_t c = f->reg[0x30 + 0x10 * i];
        if (!(c & 0x08)) continue;
        if (best < 0 || (c & 3) >= (f->reg[0x30 + 0x10 * best] & 3)) best = i;   /* tie: higher buffer */
    }
    if (best < 0) return false;
    can_frame_t fr;
    decode_tx(&f->reg[0x31 + 0x10 * best], &fr);
    if (f->nsent < FAKE_SENT_MAX) f->sent[f->nsent++] = fr;
    f->reg[0x30 + 0x10 * best] &= (uint8_t)~0x08;
    f->reg[CANINTF] |= (uint8_t)(0x04 << best);
    if (m == 2) fake_inject(f, &fr);
    return true;
}
