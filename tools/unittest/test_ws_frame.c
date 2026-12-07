/* SPDX-License-Identifier: Apache-2.0 */
/* core/ws/ws_frame.c: the client-frame parser and the server frame header. */
#include <stdio.h>
#include <stdlib.h>

#include "ws_frame.h"
#include "utest.h"

/* ---- a client frame, built with every field under the test's control ---- */
typedef struct {
    bool fin, masked;
    uint8_t rsv;              /* 0..7 into bits 6..4 */
    uint8_t op;
    int form;                 /* 0: shortest; 16 or 64: force that length form */
    uint64_t len_field;       /* the length written (normally the payload length) */
    bool len_override;
} fr_t;

static size_t build(uint8_t *out, fr_t f, const uint8_t *pl, size_t n, uint32_t mask) {
    size_t o = 0;
    uint64_t L = f.len_override ? f.len_field : n;
    out[o++] = (uint8_t)((f.fin ? 0x80 : 0) | (f.rsv & 7) << 4 | (f.op & 15));
    uint8_t m = f.masked ? 0x80 : 0;
    int form = f.form ? f.form : L < 126 ? 7 : L <= 0xffff ? 16 : 64;
    if (form == 7) out[o++] = (uint8_t)(m | L);
    else if (form == 16) { out[o++] = m | 126; out[o++] = (uint8_t)(L >> 8); out[o++] = (uint8_t)L; }
    else { out[o++] = m | 127; for (int i = 0; i < 8; i++) out[o++] = (uint8_t)(L >> (56 - 8 * i)); }
    uint8_t mk[4] = {(uint8_t)(mask >> 24), (uint8_t)(mask >> 16), (uint8_t)(mask >> 8), (uint8_t)mask};
    if (f.masked) for (int i = 0; i < 4; i++) out[o++] = mk[i];
    for (size_t i = 0; i < n; i++) out[o++] = f.masked ? pl[i] ^ mk[i & 3] : pl[i];
    return o;
}

static fr_t F(uint8_t op) { fr_t f = {.fin = true, .masked = true, .op = op}; return f; }

/* feed buf whole; one result */
typedef struct { ws_rx_result_t res; size_t used; ws_msg_t m; uint16_t code; uint8_t copy[WS_RX_MAX]; } out_t;

static out_t feed(ws_rx_t *r, const uint8_t *b, size_t n) {
    out_t o;
    memset(&o, 0, sizeof o);
    uint8_t *h = malloc(n ? n : 1);         /* exact size: ASan sees overreads */
    memcpy(h, b, n);
    o.res = ws_rx_feed(r, h, n, &o.used, &o.m, &o.code);
    /* the copy: m.data points into the parser, and o is returned by value */
    if (o.res == WS_RX_MSG) memcpy(o.copy, o.m.data, o.m.len);
    o.m.data = NULL;
    free(h);
    return o;
}

/* one frame, fed whole to a fresh parser: its error code, 0 for a message */
static int verdict(fr_t f, const uint8_t *pl, size_t n) {
    uint8_t buf[512];
    size_t len = build(buf, f, pl, n, 0x11223344);
    ws_rx_t r;
    ws_rx_init(&r);
    out_t o = feed(&r, buf, len);
    if (o.res == WS_RX_MSG) return o.used == len ? 0 : -1;
    if (o.res == WS_RX_ERR) return o.code;
    return -2;                                 /* MORE: incomplete */
}

/* ---- a stream of frames fed in pieces: the sequence of events ---- */
typedef struct { int n; uint8_t op[64]; size_t len[64]; uint32_t sum[64]; uint16_t cc[64]; uint16_t err; } trace_t;

static uint32_t sum(const uint8_t *p, size_t n) { uint32_t s = 7; for (size_t i = 0; i < n; i++) s = s * 31 + p[i]; return s; }

/* split: 0 whole, 1 byte by byte, 2 random pieces */
static trace_t run(const uint8_t *b, size_t n, int split) {
    trace_t t;
    memset(&t, 0, sizeof t);
    ws_rx_t r;
    ws_rx_init(&r);
    size_t pos = 0;
    while (pos < n && !t.err) {
        size_t piece = split == 0 ? n - pos : split == 1 ? 1 : 1 + (size_t)rand() % 40;
        if (piece > n - pos) piece = n - pos;
        size_t off = 0;
        while (off < piece && !t.err) {
            out_t o = feed(&r, b + pos + off, piece - off);
            if (o.used > piece - off) { t.err = 9999; break; }
            off += o.used;
            if (o.res == WS_RX_ERR) t.err = o.code;
            else if (o.res == WS_RX_MSG) {
                if (t.n < 64) { t.op[t.n] = o.m.op; t.len[t.n] = o.m.len; t.sum[t.n] = sum(o.copy, o.m.len); t.cc[t.n] = o.m.close_code; }
                t.n++;
            } else if (o.used != piece - (off - o.used)) { t.err = 9998; break; }   /* MORE takes all */
        }
        pos += piece;
    }
    return t;
}

static bool same(const trace_t *a, const trace_t *b) {
    if (a->n != b->n || a->err != b->err) return false;
    for (int i = 0; i < a->n && i < 64; i++)
        if (a->op[i] != b->op[i] || a->len[i] != b->len[i] || a->sum[i] != b->sum[i] || a->cc[i] != b->cc[i]) return false;
    return true;
}

/* decode a server header (for the builder's round trip) */
static uint64_t server_len(const uint8_t *h, size_t *hl) {
    uint8_t l7 = h[1] & 0x7f;
    if (l7 < 126) { *hl = 2; return l7; }
    if (l7 == 126) { *hl = 4; return (uint64_t)h[2] << 8 | h[3]; }
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v = v << 8 | h[2 + i];
    *hl = 10;
    return v;
}

int main(void) {
    uint8_t pl[300], buf[4096];
    for (int i = 0; i < 300; i++) pl[i] = (uint8_t)(0x20 + i % 95);    /* printable ASCII */

    /* ---- valid frames ---- */
    {
        ws_rx_t r;
        ws_rx_init(&r);
        size_t n = build(buf, F(WS_OP_TEXT), (const uint8_t *)"{\"sub\":\"log\"}", 13, 0xdeadbeef);
        out_t o = feed(&r, buf, n);
        CHECK_EQ_INT(o.res, WS_RX_MSG);
        CHECK_EQ_INT(o.used, n);
        CHECK_EQ_INT(o.m.op, WS_OP_TEXT);
        CHECK_EQ_INT(o.m.len, 13);
        CHECK(memcmp(o.copy, "{\"sub\":\"log\"}", 13) == 0);
        /* the same parser takes the next frame */
        n = build(buf, F(WS_OP_BIN), (const uint8_t *)"\x00\xff\x80", 3, 0x01020304);
        o = feed(&r, buf, n);
        CHECK_EQ_INT(o.res, WS_RX_MSG);
        CHECK_EQ_INT(o.m.op, WS_OP_BIN);
        CHECK(o.m.len == 3 && o.copy[0] == 0 && o.copy[1] == 0xff && o.copy[2] == 0x80);
    }
    /* lengths at every form boundary the parser accepts */
    {
        size_t lens[] = {0, 1, 125, 126, 127, 255, WS_RX_MAX};
        for (size_t k = 0; k < sizeof lens / sizeof lens[0]; k++) {
            CHECK_EQ_INT(verdict(F(WS_OP_TEXT), pl, lens[k]), 0);
            CHECK_EQ_INT(verdict(F(WS_OP_BIN), pl, lens[k]), 0);
        }
    }
    /* text: 0x20..0x7e only */
    {
        uint8_t t[3] = {'a', 0, 'b'};
        int bad = 0, good = 0;
        for (int c = 0; c < 256; c++) {
            t[1] = (uint8_t)c;
            int v = verdict(F(WS_OP_TEXT), t, 3);
            if (c >= 0x20 && c <= 0x7e) good += v == 0; else bad += v == WS_CLOSE_BAD_DATA;
        }
        CHECK_EQ_INT(good, 95);
        CHECK_EQ_INT(bad, 161);
        /* binary carries any byte */
        int bin = 0;
        for (int c = 0; c < 256; c++) { t[1] = (uint8_t)c; bin += verdict(F(WS_OP_BIN), t, 3) == 0; }
        CHECK_EQ_INT(bin, 256);
        CHECK_EQ_INT(verdict(F(WS_OP_TEXT), (const uint8_t *)"\xc3\xa9", 2), WS_CLOSE_BAD_DATA);   /* UTF-8 too */
    }
    /* control frames */
    CHECK_EQ_INT(verdict(F(WS_OP_PING), pl, 0), 0);
    CHECK_EQ_INT(verdict(F(WS_OP_PING), pl, 125), 0);
    CHECK_EQ_INT(verdict(F(WS_OP_PONG), pl, 7), 0);
    {
        ws_rx_t r;
        ws_rx_init(&r);
        size_t n = build(buf, F(WS_OP_CLOSE), pl, 0, 5);
        out_t o = feed(&r, buf, n);
        CHECK_EQ_INT(o.res, WS_RX_MSG);
        CHECK_EQ_INT(o.m.close_code, WS_CLOSE_NO_STATUS);
        uint8_t c[10] = {0x03, 0xe9, 'b', 'y', 'e', 0xc3, 0xa9};          /* 1001 + a non-ASCII reason */
        n = build(buf, F(WS_OP_CLOSE), c, 7, 9);
        o = feed(&r, buf, n);
        CHECK_EQ_INT(o.res, WS_RX_MSG);
        CHECK_EQ_INT(o.m.close_code, 1001);
        CHECK_EQ_INT(o.m.len, 7);
    }
    /* close codes: valid ones accepted, everything else 1002 */
    {
        int acc = 0;
        for (uint32_t code = 0; code < 65536; code++) {
            uint8_t c[2] = {(uint8_t)(code >> 8), (uint8_t)code};
            int v = verdict(F(WS_OP_CLOSE), c, 2);
            bool valid = (code >= 1000 && code <= 1003) || (code >= 1007 && code <= 1014) ||
                         (code >= 3000 && code <= 4999);
            if (valid ? v == 0 : v == WS_CLOSE_PROTOCOL) acc++;
            CHECK_EQ_INT(ws_close_code_valid((uint16_t)code), valid);
            if (utest_failures > 20) break;
        }
        CHECK_EQ_INT(acc, 65536);
        CHECK_EQ_INT(verdict(F(WS_OP_CLOSE), pl, 1), WS_CLOSE_PROTOCOL);  /* one byte: no code */
    }

    /* ---- violations ---- */
    fr_t f;
    f = F(WS_OP_TEXT); f.masked = false; CHECK_EQ_INT(verdict(f, pl, 5), WS_CLOSE_PROTOCOL);
    f = F(WS_OP_PING); f.masked = false; CHECK_EQ_INT(verdict(f, pl, 0), WS_CLOSE_PROTOCOL);
    for (uint8_t rsv = 1; rsv < 8; rsv++) { f = F(WS_OP_TEXT); f.rsv = rsv; CHECK_EQ_INT(verdict(f, pl, 5), WS_CLOSE_PROTOCOL); }
    for (uint8_t op = 3; op < 8; op++) CHECK_EQ_INT(verdict(F(op), pl, 5), WS_CLOSE_PROTOCOL);
    for (uint8_t op = 11; op < 16; op++) CHECK_EQ_INT(verdict(F(op), pl, 5), WS_CLOSE_PROTOCOL);
    /* fragmentation of data: refused as too big for us */
    CHECK_EQ_INT(verdict(F(WS_OP_CONT), pl, 5), WS_CLOSE_TOO_BIG);
    f = F(WS_OP_TEXT); f.fin = false; CHECK_EQ_INT(verdict(f, pl, 5), WS_CLOSE_TOO_BIG);
    f = F(WS_OP_BIN); f.fin = false; CHECK_EQ_INT(verdict(f, pl, 0), WS_CLOSE_TOO_BIG);
    /* control: FIN, 125 bytes, 7-bit length form only */
    f = F(WS_OP_PING); f.fin = false; CHECK_EQ_INT(verdict(f, pl, 5), WS_CLOSE_PROTOCOL);
    f = F(WS_OP_CLOSE); f.fin = false; CHECK_EQ_INT(verdict(f, pl, 0), WS_CLOSE_PROTOCOL);
    CHECK_EQ_INT(verdict(F(WS_OP_PING), pl, 126), WS_CLOSE_PROTOCOL);
    f = F(WS_OP_PONG); f.form = 16; CHECK_EQ_INT(verdict(f, pl, 5), WS_CLOSE_PROTOCOL);
    /* too big: known from the header, before any payload */
    CHECK_EQ_INT(verdict(F(WS_OP_TEXT), pl, WS_RX_MAX + 1), WS_CLOSE_TOO_BIG);
    {
        ws_rx_t r;
        ws_rx_init(&r);
        size_t n = build(buf, F(WS_OP_BIN), pl, 300, 1);
        out_t o = feed(&r, buf, 4);                    /* 2 + 16-bit length only */
        CHECK_EQ_INT(o.res, WS_RX_ERR);
        CHECK_EQ_INT(o.code, WS_CLOSE_TOO_BIG);
        CHECK_EQ_INT(o.used, 4);
        (void)n;
        f = F(WS_OP_BIN); f.form = 64; f.len_override = true; f.len_field = 1ull << 40;
        n = build(buf, f, pl, 0, 1);
        ws_rx_init(&r);
        o = feed(&r, buf, n);
        CHECK_EQ_INT(o.res, WS_RX_ERR);
        CHECK_EQ_INT(o.code, WS_CLOSE_TOO_BIG);
        CHECK_EQ_INT(o.used, 10);
    }
    /* non-minimal lengths and the 64-bit top bit */
    f = F(WS_OP_TEXT); f.form = 16; CHECK_EQ_INT(verdict(f, pl, 5), WS_CLOSE_PROTOCOL);
    f = F(WS_OP_TEXT); f.form = 16; CHECK_EQ_INT(verdict(f, pl, 125), WS_CLOSE_PROTOCOL);
    f = F(WS_OP_TEXT); f.form = 16; CHECK_EQ_INT(verdict(f, pl, 126), 0);
    f = F(WS_OP_TEXT); f.form = 64; CHECK_EQ_INT(verdict(f, pl, 200), WS_CLOSE_PROTOCOL);
    f = F(WS_OP_BIN); f.form = 64; f.len_override = true; f.len_field = 0xffff;
    CHECK_EQ_INT(verdict(f, pl, 0), WS_CLOSE_PROTOCOL);
    f = F(WS_OP_BIN); f.form = 64; f.len_override = true; f.len_field = 0x10000;
    CHECK_EQ_INT(verdict(f, pl, 0), WS_CLOSE_TOO_BIG);   /* minimal, then too big */
    f = F(WS_OP_BIN); f.form = 64; f.len_override = true; f.len_field = 1ull << 63;
    CHECK_EQ_INT(verdict(f, pl, 0), WS_CLOSE_PROTOCOL);

    /* a violation is final: every later feed gives the same code, takes nothing */
    {
        ws_rx_t r;
        ws_rx_init(&r);
        f = F(WS_OP_TEXT); f.masked = false;
        size_t n = build(buf, f, pl, 5, 0);
        out_t o = feed(&r, buf, n);
        CHECK_EQ_INT(o.res, WS_RX_ERR);
        CHECK_EQ_INT(o.used, 2);
        n = build(buf, F(WS_OP_TEXT), pl, 5, 3);
        o = feed(&r, buf, n);
        CHECK_EQ_INT(o.res, WS_RX_ERR);
        CHECK_EQ_INT(o.code, WS_CLOSE_PROTOCOL);
        CHECK_EQ_INT(o.used, 0);
        o = feed(&r, buf, 0);
        CHECK_EQ_INT(o.res, WS_RX_ERR);
    }
    /* empty input */
    {
        ws_rx_t r;
        ws_rx_init(&r);
        out_t o = feed(&r, buf, 0);
        CHECK_EQ_INT(o.res, WS_RX_MORE);
        CHECK_EQ_INT(o.used, 0);
    }

    /* ---- streams in pieces: whole, byte by byte, random splits agree ---- */
    srand(42);
    {
        int agree = 0, runs = 0, with_err = 0;
        for (int k = 0; k < 3000; k++) {
            size_t n = 0;
            int frames = 1 + rand() % 8;
            for (int j = 0; j < frames && n < sizeof buf - 400; j++) {
                int kind = rand() % 10;
                fr_t g = F(WS_OP_TEXT);
                size_t len = (size_t)rand() % 140;
                if (kind < 3) g.op = WS_OP_TEXT;
                else if (kind < 6) { g.op = WS_OP_BIN; len = (size_t)rand() % (WS_RX_MAX + 1); }
                else if (kind == 6) { g.op = WS_OP_PING; len %= 126; }
                else if (kind == 7) { g.op = WS_OP_PONG; len %= 126; }
                else if (kind == 8) { g.op = WS_OP_CLOSE; len = 2; }
                else {
                    /* sometimes a bad frame */
                    int b = rand() % 4;
                    if (b == 0) g.masked = false;
                    else if (b == 1) g.rsv = 1;
                    else if (b == 2) { g.op = WS_OP_BIN; len = WS_RX_MAX + 1 + (size_t)rand() % 30; }
                    else g.fin = false;
                }
                uint8_t p2[300];
                for (size_t i = 0; i < len; i++) p2[i] = g.op == WS_OP_BIN ? (uint8_t)rand() : pl[i];
                if (g.op == WS_OP_CLOSE) { p2[0] = 0x03; p2[1] = 0xe8; }
                n += build(buf + n, g, p2, len, (uint32_t)rand());
            }
            trace_t a = run(buf, n, 0), b = run(buf, n, 1), c = run(buf, n, 2);
            runs++;
            if (same(&a, &b) && same(&a, &c) && a.err != 9999 && a.err != 9998) agree++;
            if (a.err) with_err++;
        }
        CHECK_EQ_INT(agree, runs);
        CHECK(with_err > 100 && with_err < runs);
    }
    /* random bytes: no crash, ASan clean, the three ways agree */
    {
        int agree = 0;
        for (int k = 0; k < 20000; k++) {
            size_t n = (size_t)rand() % 400;
            for (size_t i = 0; i < n; i++) buf[i] = (uint8_t)rand();
            if (n && rand() % 2) buf[1] |= 0x80;            /* masked more often */
            if (n && rand() % 2) buf[0] &= 0x8f;            /* no RSV more often */
            trace_t a = run(buf, n, 0), b = run(buf, n, 1), c = run(buf, n, 2);
            if (same(&a, &b) && same(&a, &c)) agree++;
        }
        CHECK_EQ_INT(agree, 20000);
    }

    /* ---- the server header ---- */
    {
        uint64_t lens[] = {0, 1, 125, 126, 127, 0xffff, 0x10000, 4096, 0x123456789ull};
        size_t want[] = {2, 2, 2, 4, 4, 4, 10, 4, 10};
        for (size_t k = 0; k < sizeof lens / sizeof lens[0]; k++) {
            uint8_t h[WS_HEAD_MAX + 4];
            memset(h, 0xaa, sizeof h);
            size_t hl = ws_frame_head(h, WS_OP_BIN, lens[k]), dl;
            CHECK_EQ_INT(hl, want[k]);
            CHECK_EQ_INT(h[0], 0x82);                       /* FIN, binary */
            CHECK_EQ_INT(h[1] & 0x80, 0);                   /* never masked */
            CHECK(server_len(h, &dl) == lens[k]);
            CHECK_EQ_INT(dl, hl);
            CHECK_EQ_INT(h[hl], 0xaa);                      /* nothing written past it */
        }
        uint8_t h[WS_HEAD_MAX];
        CHECK_EQ_INT(ws_frame_head(h, WS_OP_TEXT, 3), 2);
        CHECK_EQ_INT(h[0], 0x81);
        CHECK_EQ_INT(ws_frame_head(h, WS_OP_CLOSE, 2), 2);
        CHECK_EQ_INT(h[0], 0x88);
        CHECK_EQ_INT(ws_frame_head(h, WS_OP_PONG, 0), 2);
        CHECK_EQ_INT(h[0], 0x8a);
    }

    UTEST_MAIN_END();
}
