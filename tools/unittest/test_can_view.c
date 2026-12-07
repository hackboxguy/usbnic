/* SPDX-License-Identifier: Apache-2.0 */
/* apps/can/can_view.c: the CAN view's batch format, against a decoder
 * written from the format description (can_view.h): round trip of every
 * frame kind, the time across a 2^32 us wrap inside a batch, the size
 * limit, frames refused when their time cannot be written. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "can_view.h"
#include "utest.h"

static uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* decode a batch into out[]; -1 if malformed */
static int decode(const uint8_t *b, size_t len, can_frame_t *out, int max, uint8_t *flags) {
    if (len < 8 || b[0] != 1) return -1;
    *flags = b[1];
    int count = b[2] | b[3] << 8;
    uint32_t t_hi = get32(b + 4), lo0 = 0;
    size_t o = 8;
    for (int i = 0; i < count; i++) {
        if (i >= max || o + 9 > len) return -1;
        uint32_t lo = get32(b + o), idf = get32(b + o + 4);
        uint8_t dlc = b[o + 8];
        if (i == 0) lo0 = lo;
        can_frame_t *f = &out[i];
        memset(f, 0, sizeof *f);
        f->t_us = (uint64_t)(t_hi + (lo < lo0)) << 32 | lo;
        f->id = idf & 0x1FFFFFFF;
        f->flags = (uint8_t)((idf >> 29 & 1 ? CAN_RTR : 0) | (idf >> 30 & 1 ? CAN_EXT : 0) | (idf >> 31 ? CAN_TXD : 0));
        f->dlc = dlc;
        size_t nd = (f->flags & CAN_RTR) ? 0 : dlc;
        if (dlc > 8 || o + 9 + nd > len) return -1;
        memcpy(f->data, b + o + 9, nd);
        o += 9 + nd;
    }
    return o == len ? count : -1;
}

static can_frame_t rnd_frame(uint64_t t) {
    can_frame_t f = {0};
    f.t_us = t;
    f.flags = (uint8_t)(rand() & (CAN_EXT | CAN_RTR | CAN_TXD));
    f.id = (f.flags & CAN_EXT) ? (uint32_t)rand() & 0x1FFFFFFF : (uint32_t)rand() & 0x7FF;
    f.dlc = (uint8_t)(rand() % 9);
    if (!(f.flags & CAN_RTR)) for (int k = 0; k < f.dlc; k++) f.data[k] = (uint8_t)rand();
    return f;
}

static bool same(const can_frame_t *a, const can_frame_t *b) {
    return a->t_us == b->t_us && a->id == b->id && a->flags == b->flags && a->dlc == b->dlc &&
           !memcmp(a->data, b->data, 8);
}

static can_view_t V;

int main(void) {
    srand(4242);
    static can_frame_t in[200], out[200];
    uint8_t fl;

    /* round trip, many batches; times start below a 2^32 wrap and cross it */
    uint64_t t = 0xFFFF0000ull;
    int frames = 0, batches = 0, bad = 0;
    for (int run = 0; run < 3000; run++) {
        can_view_reset(&V);
        int n = 0;
        for (;;) {
            can_frame_t f = rnd_frame(t);
            if (!can_view_add(&V, &f, 0)) break;
            in[n++] = f;
            t += (uint64_t)(rand() % 300);
        }
        CHECK(V.len <= CAN_VIEW_BUF && V.len + CAN_VIEW_FRAME_MAX > CAN_VIEW_BUF - 0);   /* full when refused */
        int got = decode(V.b, V.len, out, 200, &fl);
        CHECK_EQ_INT(got, n);
        for (int i = 0; i < n && i < got; i++) bad += !same(&in[i], &out[i]);
        frames += n; batches++;
        if (run % 500 == 0) t = ((t >> 32) + 1) << 32 | 0xFFFFF000u;   /* next run crosses a wrap */
    }
    CHECK_EQ_INT(bad, 0);
    CHECK(frames > batches * 70);

    /* 8-byte frames: 81 fit (8 + 81 * 17 = 1385 <= 1400) */
    can_view_reset(&V);
    int k = 0;
    can_frame_t f8 = {.t_us = 5, .id = 0x123, .dlc = 8};
    while (can_view_add(&V, &f8, 0)) k++;
    CHECK_EQ_INT(k, 81);
    CHECK_EQ_INT(V.len, 8 + 81 * 17);

    /* time rules */
    can_view_reset(&V);
    can_frame_t a = {.t_us = 0x500000010ull, .id = 1}, b = a;
    CHECK(can_view_add(&V, &a, 7));
    CHECK_EQ_INT(V.first_ms, 7);
    b.t_us = 0x50000000Full;                        /* older than the first: refused */
    CHECK(!can_view_add(&V, &b, 8));
    b.t_us = 0x60000000Full;                        /* next high word, low below the first's: fits */
    CHECK(can_view_add(&V, &b, 8));
    b.t_us = 0x600000010ull;                        /* a full 2^32 later: refused */
    CHECK(!can_view_add(&V, &b, 8));
    b.t_us = 0x700000000ull;
    CHECK(!can_view_add(&V, &b, 8));
    CHECK_EQ_INT(decode(V.b, V.len, out, 200, &fl), 2);
    CHECK(out[1].t_us == 0x60000000Full && fl == 0);
    CHECK_EQ_INT(V.first_ms, 7);

    /* flags; dlc above 8 is written as 8; RTR keeps its dlc, carries no data */
    can_view_reset(&V);
    can_view_flag(&V, CAN_VIEW_F_LOST);
    can_frame_t big = {.t_us = 1, .id = 0x7FF, .dlc = 15, .data = {1, 2, 3, 4, 5, 6, 7, 8}};
    can_frame_t rtr = {.t_us = 2, .id = 0x1FFFFFFF, .dlc = 6, .flags = CAN_RTR | CAN_EXT | CAN_TXD};
    CHECK(can_view_add(&V, &big, 0) && can_view_add(&V, &rtr, 0));
    CHECK_EQ_INT(V.len, 8 + 17 + 9);
    CHECK_EQ_INT(decode(V.b, V.len, out, 200, &fl), 2);
    CHECK(fl == CAN_VIEW_F_LOST && out[0].dlc == 8 && out[1].dlc == 6 && out[1].id == 0x1FFFFFFF);
    CHECK(get32(V.b + 8 + 17 + 4) == (0x1FFFFFFFu | 7u << 29));   /* RTR, EXT, TX bits */
    can_view_flag(&V, CAN_VIEW_F_ECHO_LOST);
    CHECK_EQ_INT(V.b[1], 3);
    can_view_reset(&V);
    CHECK(V.len == 8 && V.count == 0 && V.b[0] == 1 && V.b[1] == 0);
    UTEST_MAIN_END();
}
