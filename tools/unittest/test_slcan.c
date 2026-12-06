/* SPDX-License-Identifier: Apache-2.0 */
/* apps/can/slcan.c: line splitting, parsing and formatting. */
#include <stdlib.h>
#include <string.h>

#include "slcan.h"
#include "utest.h"

static slcan_cmd_t P(const char *s) {
    size_t n = strlen(s);
    char *b = malloc(n ? n : 1);                     /* exact size: ASan checks bounds */
    memcpy(b, s, n);
    slcan_cmd_t c;
    slcan_parse(b, n, &c);
    free(b);
    return c;
}

static int K(const char *s) { return P(s).kind; }

/* feed a whole string through the splitter: the kinds of its lines, or -1
 * for an overlong one */
static int lines(const char *s, int *kinds, int max) {
    slcan_lines_t l = {0};
    const uint8_t *p = (const uint8_t *)s;
    size_t left = strlen(s);
    int k = 0;
    while (left) {
        size_t used, n;
        const char *line;
        int r = slcan_feed(&l, p, left, &used, &line, &n);
        if (r < 0) { if (k < max) kinds[k++] = -1; return k; }
        p += used;
        left -= used;
        if (r == 1) {
            slcan_cmd_t c;
            slcan_parse(line, n, &c);
            if (k < max) kinds[k++] = c.kind;
        }
    }
    return k;
}

int main(void) {
    /* commands */
    CHECK_EQ_INT(K(""), SLC_EMPTY);
    CHECK_EQ_INT(K("O"), SLC_OPEN);
    CHECK_EQ_INT(K("L"), SLC_LISTEN);
    CHECK_EQ_INT(K("C"), SLC_CLOSE);
    CHECK_EQ_INT(K("V"), SLC_VERSION);
    CHECK_EQ_INT(K("N"), SLC_SERIAL);
    CHECK_EQ_INT(K("F"), SLC_STATUS);
    CHECK_EQ_INT(K("Z1"), SLC_TIMESTAMP);
    CHECK(P("Z1").on);
    CHECK(!P("Z0").on);
    for (int i = 0; i <= 8; i++) {
        char s[3] = {'S', (char)('0' + i), 0};
        CHECK_EQ_INT(K(s), SLC_BITRATE);
    }
    CHECK_EQ_INT(P("S0").bitrate, 10000);
    CHECK_EQ_INT(P("S6").bitrate, 500000);
    CHECK_EQ_INT(P("S8").bitrate, 1000000);
    CHECK_EQ_INT(K("S9"), SLC_UNSUPPORTED);
    /* known but not supported: BEL, the connection stays */
    CHECK_EQ_INT(K("s031C"), SLC_UNSUPPORTED);
    CHECK_EQ_INT(K("P"), SLC_UNSUPPORTED);
    CHECK_EQ_INT(K("A"), SLC_UNSUPPORTED);
    CHECK_EQ_INT(K("X1"), SLC_UNSUPPORTED);
    CHECK_EQ_INT(K("Y2"), SLC_UNSUPPORTED);
    CHECK_EQ_INT(K("d1230"), SLC_UNSUPPORTED);
    CHECK_EQ_INT(K("M00000000"), SLC_UNSUPPORTED);
    /* malformed: the connection is closed */
    CHECK_EQ_INT(K("OO"), SLC_BAD);
    CHECK_EQ_INT(K("O "), SLC_BAD);
    CHECK_EQ_INT(K("S"), SLC_BAD);
    CHECK_EQ_INT(K("SA"), SLC_BAD);
    CHECK_EQ_INT(K("S66"), SLC_BAD);
    CHECK_EQ_INT(K("Z2"), SLC_BAD);
    CHECK_EQ_INT(K("Z"), SLC_BAD);
    CHECK_EQ_INT(K("x"), SLC_BAD);
    CHECK_EQ_INT(K("GET / HTTP/1.1"), SLC_BAD);
    CHECK_EQ_INT(K("Host: 10.0.0.1"), SLC_BAD);
    CHECK_EQ_INT(K("\x01"), SLC_BAD);

    /* frames */
    slcan_cmd_t c = P("t1232AABB");
    CHECK_EQ_INT(c.kind, SLC_TX);
    CHECK_EQ_INT(c.frame.id, 0x123);
    CHECK_EQ_INT(c.frame.dlc, 2);
    CHECK_EQ_INT(c.frame.flags, 0);
    CHECK_EQ_INT(c.frame.data[0], 0xAA);
    CHECK_EQ_INT(c.frame.data[1], 0xBB);
    c = P("t7ff0");
    CHECK(c.kind == SLC_TX && c.frame.id == 0x7FF && c.frame.dlc == 0);
    c = P("T1FFFFFFF81122334455667788");
    CHECK(c.kind == SLC_TX && c.frame.id == 0x1FFFFFFF && c.frame.dlc == 8 && c.frame.flags == CAN_EXT);
    CHECK_EQ_INT(c.frame.data[7], 0x88);
    c = P("r1238");
    CHECK(c.kind == SLC_TX && c.frame.flags == CAN_RTR && c.frame.dlc == 8);
    c = P("R000000010");
    CHECK(c.kind == SLC_TX && c.frame.flags == (CAN_RTR | CAN_EXT) && c.frame.id == 1);
    c = P("t123100");
    CHECK(c.kind == SLC_TX && c.frame.data[0] == 0);
    c = P("t1232aabb");                              /* lower-case hex */
    CHECK(c.kind == SLC_TX && c.frame.data[1] == 0xBB);
    CHECK_EQ_INT(K("t800"), SLC_BAD);                /* 11-bit id > 0x7FF */
    CHECK_EQ_INT(K("T200000000"), SLC_BAD);          /* 29-bit id > 0x1FFFFFFF */
    CHECK_EQ_INT(K("t1239"), SLC_BAD);               /* DLC 9 */
    CHECK_EQ_INT(K("t1232AA"), SLC_BAD);             /* data too short */
    CHECK_EQ_INT(K("t1232AABBCC"), SLC_BAD);         /* too long */
    CHECK_EQ_INT(K("t1232AAGG"), SLC_BAD);           /* not hex */
    CHECK_EQ_INT(K("t12"), SLC_BAD);
    CHECK_EQ_INT(K("t"), SLC_BAD);
    CHECK_EQ_INT(K("r1238AA"), SLC_BAD);             /* a remote frame has no data */
    CHECK_EQ_INT(K("t12G0"), SLC_BAD);
    CHECK_EQ_INT(K("t 230"), SLC_BAD);

    /* formatting, and parsing the format back */
    can_frame_t f = {.id = 0x123, .dlc = 2, .data = {0xAA, 0xBB}};
    char out[SLCAN_FRAME_MAX + 1];
    size_t n = slcan_format(&f, false, out);
    out[n] = 0;
    CHECK_EQ_STR(out, "t1232AABB\r");
    f.t_us = 61234567ull;                            /* 61234 ms -> 1234 = 0x04D2 */
    n = slcan_format(&f, true, out);
    out[n] = 0;
    CHECK_EQ_STR(out, "t1232AABB04D2\r");
    f.t_us = (uint64_t)59999 * 1000 + 999;
    n = slcan_format(&f, true, out);
    out[n] = 0;
    CHECK_EQ_STR(out, "t1232AABBEA5F\r");             /* 59999 */
    can_frame_t e = {.id = 0x1FFFFFFF, .dlc = 8, .flags = CAN_EXT, .data = {1, 2, 3, 4, 5, 6, 7, 8}};
    e.t_us = 0;
    n = slcan_format(&e, true, out);
    CHECK_EQ_INT(n, 31);                             /* the longest line */
    CHECK(n <= SLCAN_FRAME_MAX);
    out[n] = 0;
    CHECK_EQ_STR(out, "T1FFFFFFF80102030405060708" "0000\r");
    can_frame_t r = {.id = 0x7FF, .dlc = 3, .flags = CAN_RTR};
    n = slcan_format(&r, false, out);
    out[n] = 0;
    CHECK_EQ_STR(out, "r7FF3\r");
    for (unsigned i = 0; i < 2000; i++) {             /* round trip */
        can_frame_t a = {0};
        a.flags = (uint8_t)(i & 3);
        a.id = (a.flags & CAN_EXT) ? (i * 2654435761u) & 0x1FFFFFFF : (i * 40503u) & 0x7FF;
        a.dlc = (uint8_t)(i % 9);
        for (unsigned k = 0; k < 8 && !(a.flags & CAN_RTR); k++) a.data[k] = k < a.dlc ? (uint8_t)(i * 7 + k) : 0;
        n = slcan_format(&a, false, out);
        slcan_cmd_t b;
        slcan_parse(out, n - 1, &b);
        CHECK_EQ_INT(b.kind, SLC_TX);
        CHECK(b.frame.id == a.id && b.frame.dlc == a.dlc && b.frame.flags == a.flags &&
              !memcmp(b.frame.data, a.data, 8));
    }

    /* line splitting: CR ends a line; LF right after a CR is ignored */
    int k[8];
    CHECK_EQ_INT(lines("C\rS6\r\rO\r", k, 8), 4);   /* python-can's start: C, S6, "", O */
    CHECK(k[0] == SLC_CLOSE && k[1] == SLC_BITRATE && k[2] == SLC_EMPTY && k[3] == SLC_OPEN);
    CHECK_EQ_INT(lines("O\r\nC\r\n", k, 8), 2);
    CHECK(k[0] == SLC_OPEN && k[1] == SLC_CLOSE);
    CHECK_EQ_INT(lines("O\n\r", k, 8), 1);           /* a LF inside a line is part of it */
    CHECK_EQ_INT(k[0], SLC_BAD);
    CHECK_EQ_INT(lines("0123456789012345678901234567890123456789\r", k, 8), 1);
    CHECK_EQ_INT(k[0], -1);                          /* overlong: refused before the CR */
    {
        /* byte by byte gives the same as all at once */
        const char *s = "L\rt1232AABB\rZ1\rT1FFFFFFF0\r";
        slcan_lines_t l = {0};
        int got = 0, want[] = {SLC_LISTEN, SLC_TX, SLC_TIMESTAMP, SLC_TX};
        for (size_t i = 0; s[i]; i++) {
            size_t used, ln;
            const char *line;
            int rr = slcan_feed(&l, (const uint8_t *)s + i, 1, &used, &line, &ln);
            CHECK_EQ_INT(used, 1);
            if (rr == 1) {
                slcan_cmd_t cc;
                slcan_parse(line, ln, &cc);
                CHECK(got < 4 && (int)cc.kind == want[got]);
                got++;
            }
        }
        CHECK_EQ_INT(got, 4);
    }
    {
        /* a feed stops after the first line: the rest is left for the next call */
        slcan_lines_t l = {0};
        const char *s = "O\rC\r";
        size_t used, ln;
        const char *line;
        CHECK_EQ_INT(slcan_feed(&l, (const uint8_t *)s, 4, &used, &line, &ln), 1);
        CHECK_EQ_INT(used, 2);
        CHECK_EQ_INT(slcan_feed(&l, (const uint8_t *)s + 2, 2, &used, &line, &ln), 1);
        CHECK(used == 2 && ln == 1 && line[0] == 'C');
    }
    UTEST_MAIN_END();
}
