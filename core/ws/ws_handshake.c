/* SPDX-License-Identifier: Apache-2.0 */
/* WebSocket handshake checks and the accept key. SHA-1 after FIPS 180-1 and
 * base64 after RFC 4648, written for usbnic (no external code). */
#include "ws_handshake.h"

#include <string.h>

/* ---------------------------------------------------------------- SHA-1 */

#define ROL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

static void sha1_block(uint32_t h[5], const uint8_t *p) {
    uint32_t w[16];                       /* rolling schedule: 64 B of stack, not 320 */
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        if (i >= 16) {
            uint32_t x = w[(i + 13) & 15] ^ w[(i + 8) & 15] ^ w[(i + 2) & 15] ^ w[i & 15];
            w[i & 15] = ROL(x, 1);
        }
        uint32_t f, k;
        if (i < 20)      { f = (b & c) | (~b & d);          k = 0x5a827999; }
        else if (i < 40) { f = b ^ c ^ d;                   k = 0x6ed9eba1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdc; }
        else             { f = b ^ c ^ d;                   k = 0xca62c1d6; }
        uint32_t t = ROL(a, 5) + f + e + k + w[i & 15];
        e = d; d = c; c = ROL(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

void ws_sha1(const void *data, size_t len, uint8_t out[20]) {
    uint32_t h[5] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
    const uint8_t *p = data;
    size_t left = len;
    for (; left >= 64; left -= 64, p += 64) sha1_block(h, p);
    uint8_t last[128] = {0};              /* the tail, 0x80, zeros, the bit length */
    memcpy(last, p, left);
    last[left] = 0x80;
    size_t n = left < 56 ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) last[n - 1 - i] = (uint8_t)(bits >> (8 * i));
    sha1_block(h, last);
    if (n == 128) sha1_block(h, last + 64);
    for (int i = 0; i < 5; i++) {
        out[4 * i] = (uint8_t)(h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(h[i] >> 8);
        out[4 * i + 3] = (uint8_t)h[i];
    }
}

/* ---------------------------------------------------------------- base64 */

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

bool ws_base64(const uint8_t *in, size_t n, char *out, size_t outmax) {
    size_t need = (n + 2) / 3 * 4;
    if (outmax < need + 1) return false;
    char *o = out;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < n) v |= (uint32_t)in[i + 1] << 8;
        if (i + 2 < n) v |= in[i + 2];
        *o++ = B64[v >> 18 & 63];
        *o++ = B64[v >> 12 & 63];
        *o++ = i + 1 < n ? B64[v >> 6 & 63] : '=';
        *o++ = i + 2 < n ? B64[v & 63] : '=';
    }
    *o = 0;
    return true;
}

static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool ws_key_valid(const char *key) {
    /* 16 bytes: 21 full characters, one that carries 2 bits (its low 4 bits
     * must be zero to be canonical), then "==" */
    if (strlen(key) != 24 || key[22] != '=' || key[23] != '=') return false;
    for (int i = 0; i < 22; i++)
        if (b64_val(key[i]) < 0) return false;
    return (b64_val(key[21]) & 15) == 0;
}

void ws_accept_key(const char *key, char out[WS_ACCEPT_LEN + 1]) {
    static const char GUID[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    char buf[24 + sizeof GUID];
    size_t kl = strlen(key);
    if (kl > 24) kl = 24;                 /* callers pass a valid key; never overrun */
    memcpy(buf, key, kl);
    memcpy(buf + kl, GUID, sizeof GUID - 1);
    uint8_t d[20];
    ws_sha1(buf, kl + sizeof GUID - 1, d);
    ws_base64(d, sizeof d, out, WS_ACCEPT_LEN + 1);
}

/* ---------------------------------------------------------------- the checks */

static inline char lc(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

/* header value into out; 1 present, 0 absent, -1 too long for out */
static int header(const char *hdrs, size_t len, const char *name, char *out, size_t outmax) {
    if (!http_get_header(hdrs, len, name, out, outmax)) return 0;
    return strlen(out) >= outmax - 1 ? -1 : 1;
}

static bool is_ows(char c) { return c == ' ' || c == '\t'; }

/* the comma-separated list v contains want (ci: ASCII case-insensitive) */
static bool list_has(const char *v, const char *want, bool ci) {
    size_t wl = strlen(want);
    const char *p = v;
    for (;;) {
        while (is_ows(*p)) p++;
        const char *e = p;
        while (*e && *e != ',') e++;
        const char *t = e;
        while (t > p && is_ows(t[-1])) t--;
        if ((size_t)(t - p) == wl) {
            bool eq = true;
            for (size_t i = 0; i < wl && eq; i++) eq = ci ? lc(p[i]) == lc(want[i]) : p[i] == want[i];
            if (eq) return true;
        }
        if (!*e) return false;
        p = e + 1;
    }
}

/* the list v has an entry starting with prefix: 1 and its rest equals
 * secret (compared in constant time over the secret's length), 0 none,
 * -1 one or more, none equal */
static int list_secret(const char *v, const char *prefix, const char *secret) {
    size_t pl = strlen(prefix), sl = strlen(secret);
    int found = 0;
    if (!sl) return 0;                    /* no secret set: nothing can match it */
    const char *p = v;
    for (;;) {
        while (is_ows(*p)) p++;
        const char *e = p;
        while (*e && *e != ',') e++;
        const char *t = e;
        while (t > p && is_ows(t[-1])) t--;
        if ((size_t)(t - p) >= pl && memcmp(p, prefix, pl) == 0) {
            if (!found) found = -1;
            if ((size_t)(t - p) == pl + sl) {
                uint8_t diff = 0;
                for (size_t i = 0; i < sl; i++) diff |= (uint8_t)(p[pl + i] ^ secret[i]);
                if (!diff) found = 1;
            }
        }
        if (!*e) return found;
        p = e + 1;
    }
}

static void trim_end(char *s) {
    size_t n = strlen(s);
    while (n && is_ows(s[n - 1])) s[--n] = 0;
}

static void fail(ws_hs_t *o, int status, const char *why) {
    o->status = status;
    o->why = why;
    o->accept[0] = 0;
}

void ws_handshake_check(const http_guard_t *g, const char *hdrs, size_t len, ws_hs_t *o) {
    char v[160];
    int r;

    if ((r = header(hdrs, len, "Host", v, 96)) < 0) return fail(o, 400, "header too long");
    if (!r || !http_host_allowed(g, v)) return fail(o, 403, "bad host");

    if ((r = header(hdrs, len, "Upgrade", v, 96)) < 0) return fail(o, 400, "header too long");
    if (!r || !list_has(v, "websocket", true)) return fail(o, 400, "not an upgrade");
    if ((r = header(hdrs, len, "Connection", v, 96)) < 0) return fail(o, 400, "header too long");
    if (!r || !list_has(v, "upgrade", true)) return fail(o, 400, "not an upgrade");

    if ((r = header(hdrs, len, "Sec-WebSocket-Version", v, 96)) < 0) return fail(o, 400, "header too long");
    trim_end(v);
    if (!r || strcmp(v, "13") != 0) return fail(o, 426, "version");

    char key[32];
    if ((r = header(hdrs, len, "Sec-WebSocket-Key", key, sizeof key)) < 0) return fail(o, 400, "bad key");
    trim_end(key);
    if (!r || !ws_key_valid(key)) return fail(o, 400, "bad key");

    if ((r = header(hdrs, len, "Origin", v, 96)) < 0) return fail(o, 403, "bad origin");
    if (!r) return fail(o, 403, "no origin");
    trim_end(v);
    /* http://<host> exactly: no port (the page is only served on 80, and
     * http_host_allowed() would strip one), no path, no "null" */
    if (strncmp(v, "http://", 7) != 0 || strpbrk(v + 7, ":/") || !v[7] || !http_host_allowed(g, v + 7))
        return fail(o, 403, "bad origin");

    if ((r = header(hdrs, len, "Sec-WebSocket-Protocol", v, sizeof v)) < 0) return fail(o, 400, "header too long");
    if (!r || !list_has(v, WS_PROTOCOL, false)) return fail(o, 403, "no protocol");
    r = list_secret(v, WS_TOKEN_PREFIX, g->token);
    if (r == 0) return fail(o, 403, "no token");
    if (r < 0) return fail(o, 403, "bad token");

    o->status = 0;
    o->why = "ok";
    ws_accept_key(key, o->accept);
}

size_t ws_101(char *out, size_t max, const char *accept) {
    static const char a[] = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                            "Connection: Upgrade\r\nSec-WebSocket-Accept: ";
    static const char b[] = "\r\nSec-WebSocket-Protocol: " WS_PROTOCOL "\r\n\r\n";
    size_t al = strlen(accept), n = sizeof a - 1 + al + sizeof b - 1;
    if (n > max) return 0;
    memcpy(out, a, sizeof a - 1);
    memcpy(out + sizeof a - 1, accept, al);
    memcpy(out + sizeof a - 1 + al, b, sizeof b - 1);
    return n;
}
