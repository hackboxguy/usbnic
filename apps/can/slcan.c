/* SPDX-License-Identifier: Apache-2.0 */
#include "slcan.h"

#include <string.h>

static const uint32_t rates[] = {10000, 20000, 50000, 100000, 125000, 250000, 500000, 800000, 1000000};

uint32_t slcan_bitrate(unsigned n) { return n < sizeof rates / sizeof rates[0] ? rates[n] : 0; }

int slcan_feed(slcan_lines_t *l, const uint8_t *p, size_t len, size_t *used, const char **line, size_t *n) {
    size_t i = 0;
    for (; i < len; i++) {
        uint8_t c = p[i];
        if (c == '\n' && l->after_cr && l->n == 0) { l->after_cr = false; continue; }
        l->after_cr = false;
        if (c == '\r') {
            *used = i + 1;
            *line = l->buf;
            *n = l->n;
            l->n = 0;
            l->after_cr = true;
            return 1;
        }
        if (l->n >= SLCAN_LINE_MAX) { *used = i; return -1; }
        l->buf[l->n++] = (char)c;
    }
    *used = i;
    return 0;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* k hex digits at s; false on a non-hex digit */
static bool hex(const char *s, unsigned k, uint32_t *v) {
    uint32_t x = 0;
    for (unsigned i = 0; i < k; i++) {
        int d = hexval(s[i]);
        if (d < 0) return false;
        x = x << 4 | (uint32_t)d;
    }
    *v = x;
    return true;
}

static void frame(const char *s, size_t n, slcan_cmd_t *c) {
    bool ext = s[0] == 'T' || s[0] == 'R';
    bool rtr = s[0] == 'r' || s[0] == 'R';
    unsigned idl = ext ? 8 : 3;
    uint32_t id, dlc;
    c->kind = SLC_BAD;
    if (n < 1 + idl + 1 || !hex(s + 1, idl, &id) || s[1 + idl] < '0' || s[1 + idl] > '8') return;
    if (id > (ext ? 0x1FFFFFFFu : 0x7FFu)) return;
    dlc = (uint32_t)(s[1 + idl] - '0');
    size_t want = 1 + idl + 1 + (rtr ? 0 : 2 * dlc);
    if (n != want) return;
    can_frame_t *f = &c->frame;
    memset(f, 0, sizeof *f);
    f->id = id;
    f->dlc = (uint8_t)dlc;
    f->flags = (uint8_t)((ext ? CAN_EXT : 0) | (rtr ? CAN_RTR : 0));
    for (unsigned i = 0; !rtr && i < dlc; i++) {
        uint32_t b;
        if (!hex(s + 2 + idl + 2 * i, 2, &b)) return;
        f->data[i] = (uint8_t)b;
    }
    c->kind = SLC_TX;
}

void slcan_parse(const char *s, size_t n, slcan_cmd_t *c) {
    memset(c, 0, sizeof *c);
    c->kind = SLC_BAD;
    if (n == 0) { c->kind = SLC_EMPTY; return; }
    switch (s[0]) {
    case 'S':
        if (n == 2 && s[1] >= '0' && s[1] <= '8') {
            c->kind = SLC_BITRATE;
            c->bitrate = slcan_bitrate((unsigned)(s[1] - '0'));
        } else if (n == 2 && s[1] == '9') {
            c->kind = SLC_UNSUPPORTED;                   /* some adapters: 83.3k */
        }
        return;
    case 'O': if (n == 1) c->kind = SLC_OPEN; return;
    case 'L': if (n == 1) c->kind = SLC_LISTEN; return;
    case 'C': if (n == 1) c->kind = SLC_CLOSE; return;
    case 'V': if (n == 1) c->kind = SLC_VERSION; return;
    case 'N': if (n == 1) c->kind = SLC_SERIAL; return;
    case 'F': if (n == 1) c->kind = SLC_STATUS; return;
    case 'Z':
        if (n == 2 && (s[1] == '0' || s[1] == '1')) { c->kind = SLC_TIMESTAMP; c->on = s[1] == '1'; }
        return;
    case 't': case 'T': case 'r': case 'R':
        frame(s, n, c);
        return;
    /* known elsewhere, not here: answered BEL, the connection stays */
    case 's':                                            /* BTR registers (SJA1000, 8 MHz) */
    case 'P': case 'A':                                  /* poll */
    case 'X':                                            /* auto poll */
    case 'W': case 'M': case 'm':                        /* filters */
    case 'U':                                            /* UART speed */
    case 'Q':                                            /* auto start */
    case 'Y': case 'd': case 'D': case 'b': case 'B':    /* CAN FD */
        if (n <= 30) c->kind = SLC_UNSUPPORTED;
        return;
    default:
        return;
    }
}

static const char hx[] = "0123456789ABCDEF";

size_t slcan_format(const can_frame_t *f, bool ts, char *out) {
    bool ext = f->flags & CAN_EXT, rtr = f->flags & CAN_RTR;
    char *o = out;
    *o++ = ext ? (rtr ? 'R' : 'T') : (rtr ? 'r' : 't');
    unsigned idl = ext ? 8 : 3;
    for (unsigned i = 0; i < idl; i++) *o++ = hx[(f->id >> (4 * (idl - 1 - i))) & 0xF];
    unsigned dlc = f->dlc > 8 ? 8 : f->dlc;
    *o++ = (char)('0' + dlc);
    for (unsigned i = 0; !rtr && i < dlc; i++) {
        *o++ = hx[f->data[i] >> 4];
        *o++ = hx[f->data[i] & 0xF];
    }
    if (ts) {
        uint32_t ms = (uint32_t)((f->t_us / 1000) % 60000);
        for (int i = 3; i >= 0; i--) *o++ = hx[(ms >> (4 * i)) & 0xF];
    }
    *o++ = '\r';
    return (size_t)(o - out);
}
