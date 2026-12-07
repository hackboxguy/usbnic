/* SPDX-License-Identifier: Apache-2.0 */
#include "ws_frame.h"

#include <string.h>

void ws_rx_init(ws_rx_t *r) {
    memset(r, 0, offsetof(ws_rx_t, msg));
    r->hneed = 2;
}

bool ws_close_code_valid(uint16_t c) {
    /* 1004-1006 and 1015 are reserved and must not appear in a close frame;
     * 1012-1014 are registered (IANA); 3000-4999 are for libraries and apps */
    return (c >= 1000 && c <= 1003) || (c >= 1007 && c <= 1014) || (c >= 3000 && c <= 4999);
}

static ws_rx_result_t bad(ws_rx_t *r, uint16_t code, uint16_t *out) {
    r->err = code;
    *out = code;
    return WS_RX_ERR;
}

/* the header is complete in r->hdr[0..hlen): validate what the first two
 * bytes allow, then the length; WS_RX_MORE if fine */
static ws_rx_result_t check_first(ws_rx_t *r, uint16_t *code) {
    uint8_t b0 = r->hdr[0], b1 = r->hdr[1];
    bool fin = b0 & 0x80;
    uint8_t op = b0 & 0x0f, l7 = b1 & 0x7f;
    if (b0 & 0x70) return bad(r, WS_CLOSE_PROTOCOL, code);            /* RSV: no extensions */
    if (!(b1 & 0x80)) return bad(r, WS_CLOSE_PROTOCOL, code);         /* client frames are masked */
    if (op >= 0x8) {
        if (op > WS_OP_PONG) return bad(r, WS_CLOSE_PROTOCOL, code);
        if (!fin || l7 > WS_CTRL_MAX) return bad(r, WS_CLOSE_PROTOCOL, code);
    } else {
        if (op > WS_OP_BIN) return bad(r, WS_CLOSE_PROTOCOL, code);
        if (op == WS_OP_CONT || !fin) return bad(r, WS_CLOSE_TOO_BIG, code);   /* fragmented */
    }
    r->op = op;
    r->hneed = (uint8_t)(2 + (l7 == 126 ? 2 : l7 == 127 ? 8 : 0) + 4);
    return WS_RX_MORE;
}

static ws_rx_result_t check_len(ws_rx_t *r, uint16_t *code) {
    uint8_t l7 = r->hdr[1] & 0x7f;
    uint64_t len = l7;
    if (l7 == 126) {
        len = (uint64_t)r->hdr[2] << 8 | r->hdr[3];
        if (len < 126) return bad(r, WS_CLOSE_PROTOCOL, code);        /* not minimal */
    } else if (l7 == 127) {
        len = 0;
        for (int i = 0; i < 8; i++) len = len << 8 | r->hdr[2 + i];
        if (len >> 63) return bad(r, WS_CLOSE_PROTOCOL, code);        /* most significant bit set */
        if (len <= 0xffff) return bad(r, WS_CLOSE_PROTOCOL, code);    /* not minimal */
    }
    if (len > WS_RX_MAX) return bad(r, WS_CLOSE_TOO_BIG, code);
    r->plen = (uint32_t)len;
    r->got = 0;
    return WS_RX_MORE;
}

/* the payload is complete and unmasked: the message, or a violation */
static ws_rx_result_t finish(ws_rx_t *r, ws_msg_t *m, uint16_t *code) {
    m->op = r->op;
    m->data = r->msg;
    m->len = r->plen;
    m->close_code = 0;
    if (r->op == WS_OP_TEXT) {
        for (uint32_t i = 0; i < r->plen; i++)
            if (r->msg[i] < 0x20 || r->msg[i] > 0x7e) return bad(r, WS_CLOSE_BAD_DATA, code);
    } else if (r->op == WS_OP_CLOSE) {
        if (r->plen == 1) return bad(r, WS_CLOSE_PROTOCOL, code);
        if (r->plen >= 2) {
            uint16_t c = (uint16_t)(r->msg[0] << 8 | r->msg[1]);
            if (!ws_close_code_valid(c)) return bad(r, WS_CLOSE_PROTOCOL, code);
            m->close_code = c;
        } else {
            m->close_code = WS_CLOSE_NO_STATUS;
        }
        /* the reason text is not looked at: no UTF-8 validator (it is never used) */
    }
    r->hlen = 0;                   /* ready for the next frame */
    r->hneed = 2;
    return WS_RX_MSG;
}

ws_rx_result_t ws_rx_feed(ws_rx_t *r, const uint8_t *p, size_t n, size_t *used,
                          ws_msg_t *msg, uint16_t *code) {
    size_t i = 0;
    *used = 0;
    if (r->err) { *code = r->err; return WS_RX_ERR; }
    while (r->hlen < r->hneed && i < n) {
        r->hdr[r->hlen++] = p[i++];
        ws_rx_result_t s = WS_RX_MORE;
        if (r->hlen == 2) {
            s = check_first(r, code);
            if (s == WS_RX_MORE && r->hneed == 6) s = check_len(r, code);   /* 7-bit length */
        } else if (r->hlen == r->hneed - 4) {
            s = check_len(r, code);                                     /* 16- or 64-bit */
        }
        if (s != WS_RX_MORE) { *used = i; return s; }
    }
    if (r->hlen < r->hneed) { *used = i; return WS_RX_MORE; }
    const uint8_t *mask = r->hdr + r->hneed - 4;
    while (r->got < r->plen && i < n) {
        r->msg[r->got] = p[i++] ^ mask[r->got & 3];
        r->got++;
    }
    *used = i;
    if (r->got < r->plen) return WS_RX_MORE;
    return finish(r, msg, code);
}

size_t ws_frame_head(uint8_t out[WS_HEAD_MAX], uint8_t op, uint64_t len) {
    out[0] = (uint8_t)(0x80 | (op & 0x0f));
    if (len < 126) {
        out[1] = (uint8_t)len;
        return 2;
    }
    if (len <= 0xffff) {
        out[1] = 126;
        out[2] = (uint8_t)(len >> 8);
        out[3] = (uint8_t)len;
        return 4;
    }
    out[1] = 127;
    for (int i = 0; i < 8; i++) out[2 + i] = (uint8_t)(len >> (56 - 8 * i));
    return 10;
}
