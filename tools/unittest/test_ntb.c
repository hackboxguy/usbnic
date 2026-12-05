/* SPDX-License-Identifier: Apache-2.0 */
/* core/usb/ntb_validate.c: NTB16 structure check (USB OUT path, host-controlled). */
#include <stdlib.h>
#include <stdint.h>

#include "ntb_validate.h"
#include "utest.h"

#define MAXB 3200

static void put16(uint8_t *b, int o, unsigned v) { b[o] = (uint8_t)v; b[o + 1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *b, int o, uint32_t v) { put16(b, o, v & 0xFFFF); put16(b, o + 2, v >> 16); }

/* NTH16 at 0, NDP16 at 12 with n datagrams + terminator, datagrams after it */
static int build(uint8_t *b, int n, int dglen) {
    memset(b, 0, MAXB);
    int ndp_len = 8 + 4 * (n + 1);
    int off = 12 + ndp_len;
    put32(b, 0, 0x484D434E);          /* "NCMH" */
    put16(b, 4, 12);                  /* wHeaderLength */
    put16(b, 6, 0);                   /* wSequence */
    put16(b, 10, 12);                 /* wNdpIndex */
    put32(b, 12, 0x304D434E);         /* "NCM0" */
    put16(b, 16, (unsigned)ndp_len);
    put16(b, 18, 0);                  /* wNextNdpIndex */
    for (int i = 0; i < n; i++) {
        put16(b, 20 + 4 * i, (unsigned)off);
        put16(b, 22 + 4 * i, (unsigned)dglen);
        memset(b + off, 0xA5, (size_t)dglen);
        off += dglen;
    }
    put16(b, 8, (unsigned)off);       /* wBlockLength */
    return off;
}

/* exact-size heap copy, so ASan catches any read past len */
static int check(const uint8_t *b, int len) {
    uint8_t *h = malloc((size_t)len);
    memcpy(h, b, (size_t)len);
    int r = ncm_ntb_validate(h, (uint32_t)len, MAXB);
    free(h);
    return r;
}

int main(void) {
    uint8_t b[MAXB];
    int len;

    len = build(b, 1, 60);
    CHECK(check(b, len));
    len = build(b, 6, 400);           /* six datagrams, like profile P0 */
    CHECK(check(b, len));
    put32(b, 12, 0x314D434E);         /* NCM1 signature also accepted */
    CHECK(check(b, len));

    /* header */
    len = build(b, 1, 60); put32(b, 0, 0x484D434F);  CHECK(!check(b, len));
    len = build(b, 1, 60); put16(b, 4, 16);          CHECK(!check(b, len));
    len = build(b, 1, 60); put16(b, 8, (unsigned)len + 1); CHECK(!check(b, len));   /* block > transfer */
    CHECK(!ncm_ntb_validate(b, (uint32_t)len, (uint32_t)len - 1));                  /* block > max */
    CHECK(!check(b, 27));                            /* shorter than NTH + NDP + 2 entries */
    CHECK(!check(b, 0));

    /* NDP position: inside the header, or too close to the end */
    len = build(b, 1, 60); put16(b, 10, 4);          CHECK(!check(b, len));
    len = build(b, 1, 60); put16(b, 10, 11);         CHECK(!check(b, len));
    len = build(b, 1, 60); put16(b, 10, (unsigned)len - 15); CHECK(!check(b, len));

    /* NDP contents */
    len = build(b, 1, 60); put32(b, 12, 0x324D434E); CHECK(!check(b, len));       /* bad sig */
    len = build(b, 1, 60); put16(b, 16, 12);         CHECK(!check(b, len));       /* too short */
    len = build(b, 1, 60); put16(b, 18, 40);         CHECK(!check(b, len));       /* next NDP */
    len = build(b, 1, 60); put16(b, 24, 99);         CHECK(!check(b, len));       /* terminator != 0 */

    /* NDP length beyond the transfer (an over-read before the USBNIC fix) */
    len = build(b, 1, 60); put16(b, 16, 0xFFF0);     CHECK(!check(b, len));
    /* datagram past the end */
    len = build(b, 1, 60); put16(b, 20, (unsigned)len + 1); CHECK(!check(b, len));
    len = build(b, 1, 60); put16(b, 22, 61);         CHECK(!check(b, len));
    len = build(b, 1, 60); put16(b, 20, 0xFFFF); put16(b, 22, 0xFFFF); CHECK(!check(b, len));
    /* an early 0/0 entry ends the list; later garbage is not walked */
    len = build(b, 2, 60); put16(b, 20, 0); put16(b, 22, 0);
    CHECK(check(b, len));

    /* random mutations of valid NTBs: must never read out of bounds (ASan) */
    srand(1);
    int accepted = 0;
    for (int it = 0; it < 200000; it++) {
        len = build(b, 1 + rand() % 8, 1 + rand() % 300);
        int muts = 1 + rand() % 4;
        for (int m = 0; m < muts; m++) {
            int o = rand() % (len < 64 ? len : 64);
            b[o] = (uint8_t)rand();
        }
        int cut = rand() % 4 == 0 ? rand() % len : len;
        accepted += check(b, cut);
    }
    CHECK(accepted > 0);
    UTEST_MAIN_END();
}
