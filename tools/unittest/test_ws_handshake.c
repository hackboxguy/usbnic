/* SPDX-License-Identifier: Apache-2.0 */
/* core/ws/ws_handshake.c: SHA-1, base64, the key, and the upgrade checks. */
#include <stdio.h>
#include <stdlib.h>

#include "ws_handshake.h"
#include "utest.h"

#define TOK "0123456789abcdef0123456789abcdef"

static const http_guard_t G = {
    .ip = "10.202.28.1", .hostname = "probe-44ea", .alias = "probe.usb",
    .token_header = "X-Usbnic-Token", .token = TOK,
};

static void hex(const uint8_t *d, size_t n, char *out) {
    for (size_t i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", d[i]);
}

static const char *sha1_hex(const void *data, size_t len) {
    static char out[41];
    uint8_t d[20];
    ws_sha1(data, len, d);
    hex(d, 20, out);
    return out;
}

static const char *b64(const char *s) {
    static char out[64];
    if (!ws_base64((const uint8_t *)s, strlen(s), out, sizeof out)) return "(too small)";
    return out;
}

/* ---- a request to vary: one header line per field, NULL = left out ---- */
typedef struct {
    const char *host, *upgrade, *connection, *version, *key, *origin, *protocol, *extra;
} req_t;

static const req_t BASE = {
    .host = "10.202.28.1", .upgrade = "websocket", .connection = "Upgrade", .version = "13",
    .key = "dGhlIHNhbXBsZSBub25jZQ==", .origin = "http://10.202.28.1",
    .protocol = "usbnic.1, t." TOK, .extra = NULL,
};

static ws_hs_t check(const req_t *q) {
    char buf[2048];
    size_t n = 0;
#define LINE(name, v) if (v) n += (size_t)snprintf(buf + n, sizeof buf - n, name ": %s\r\n", v)
    LINE("Host", q->host);
    LINE("Upgrade", q->upgrade);
    LINE("Connection", q->connection);
    LINE("Sec-WebSocket-Version", q->version);
    LINE("Sec-WebSocket-Key", q->key);
    LINE("Origin", q->origin);
    LINE("Sec-WebSocket-Protocol", q->protocol);
#undef LINE
    if (q->extra) n += (size_t)snprintf(buf + n, sizeof buf - n, "%s", q->extra);
    n += (size_t)snprintf(buf + n, sizeof buf - n, "\r\n");
    char *h = malloc(n);                    /* not NUL-terminated: ASan checks bounds */
    memcpy(h, buf, n);
    ws_hs_t o;
    memset(&o, 0x55, sizeof o);
    ws_handshake_check(&G, h, n, &o);
    free(h);
    return o;
}

#define EXPECT(q, st, w) do { ws_hs_t _o = check(&(q)); CHECK_EQ_INT(_o.status, st); \
    CHECK_EQ_STR(_o.why, w); if (st) CHECK_EQ_STR(_o.accept, ""); } while (0)

int main(void) {
    /* ---- SHA-1: FIPS 180-1 / RFC 3174 vectors ---- */
    CHECK_EQ_STR(sha1_hex("", 0), "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    CHECK_EQ_STR(sha1_hex("abc", 3), "a9993e364706816aba3e25717850c26c9cd0d89d");
    const char *v448 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK_EQ_STR(sha1_hex(v448, strlen(v448)), "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    char *mil = malloc(1000000);
    memset(mil, 'a', 1000000);
    CHECK_EQ_STR(sha1_hex(mil, 1000000), "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
    free(mil);
    /* every length 0..199 (padding into one or two final blocks): SHA-1 over
     * the 200 digests, reference from Python's hashlib */
    {
        uint8_t all[200 * 20], data[200];
        for (int n = 0; n < 200; n++) {
            for (int i = 0; i < n; i++) data[i] = (uint8_t)(i * 7 + 3);
            ws_sha1(data, (size_t)n, all + 20 * n);
        }
        CHECK_EQ_STR(sha1_hex(all, sizeof all), "8b12ee1d73de5287db7fc3d864d1c732ac699e94");
    }

    /* ---- base64: RFC 4648 section 10 ---- */
    CHECK_EQ_STR(b64(""), "");
    CHECK_EQ_STR(b64("f"), "Zg==");
    CHECK_EQ_STR(b64("fo"), "Zm8=");
    CHECK_EQ_STR(b64("foo"), "Zm9v");
    CHECK_EQ_STR(b64("foob"), "Zm9vYg==");
    CHECK_EQ_STR(b64("fooba"), "Zm9vYmE=");
    CHECK_EQ_STR(b64("foobar"), "Zm9vYmFy");
    {
        uint8_t all[256];
        char out[400];
        for (int i = 0; i < 256; i++) all[i] = (uint8_t)i;
        CHECK(ws_base64(all, 256, out, sizeof out));
        CHECK_EQ_INT(strlen(out), 344);
        CHECK(strncmp(out, "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8gISIjJCUmJygpKissLS4v", 64) == 0);
        CHECK_EQ_STR(out + 340, "/w==");
        char small[9];
        CHECK(ws_base64((const uint8_t *)"foobar", 6, small, sizeof small));               /* exact fit */
        memcpy(small, "untouch", 8);
        CHECK(!ws_base64((const uint8_t *)"foobar", 6, small, 8));                        /* no room for NUL */
        CHECK_EQ_STR(small, "untouch");
        CHECK(!ws_base64((const uint8_t *)"", 0, small, 0));
    }

    /* ---- the key and the accept value (RFC 6455 1.3) ---- */
    char acc[WS_ACCEPT_LEN + 1];
    ws_accept_key("dGhlIHNhbXBsZSBub25jZQ==", acc);
    CHECK_EQ_STR(acc, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    CHECK(ws_key_valid("dGhlIHNhbXBsZSBub25jZQ=="));
    CHECK(ws_key_valid("AAAAAAAAAAAAAAAAAAAAAA=="));
    CHECK(ws_key_valid("/////////////////////w=="));
    CHECK(!ws_key_valid("/////////////////////x=="));   /* low bits set: not canonical */
    CHECK(!ws_key_valid("dGhlIHNhbXBsZSBub25jZR=="));   /* R = 17: low bits set */
    CHECK(!ws_key_valid("dGhlIHNhbXBsZSBub25jZQ="));    /* 23 */
    CHECK(!ws_key_valid("dGhlIHNhbXBsZSBub25jZQ==="));  /* 25 */
    CHECK(!ws_key_valid("dGhlIHNhbXBsZSBub25jZQQ="));   /* 17 bytes' worth */
    CHECK(!ws_key_valid("dGhlIHNhbXBsZSBub2*jZQ=="));   /* not base64 */
    CHECK(!ws_key_valid("dGhlIHNhbXBsZSBub25j=Q=="));
    CHECK(!ws_key_valid("dGhlIHNhbXBsZSBub25jZQ-="));
    CHECK(!ws_key_valid(""));
    /* every 16-byte value round-trips through our encoder as a valid key */
    srand(7);
    for (int k = 0; k < 2000; k++) {
        uint8_t raw[16];
        char key[32];
        for (int i = 0; i < 16; i++) raw[i] = (uint8_t)rand();
        CHECK(ws_base64(raw, 16, key, sizeof key));
        CHECK_EQ_INT(strlen(key), 24);
        if (!ws_key_valid(key)) { CHECK(ws_key_valid(key)); break; }
    }

    /* ---- the handshake ---- */
    ws_hs_t o = check(&BASE);
    CHECK_EQ_INT(o.status, 0);
    CHECK_EQ_STR(o.why, "ok");
    CHECK_EQ_STR(o.accept, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");

    req_t q;
    /* accepted variations */
    q = BASE; q.protocol = "t." TOK ", usbnic.1"; EXPECT(q, 0, "ok");
    q = BASE; q.protocol = "chat,usbnic.1,t." TOK ",x"; EXPECT(q, 0, "ok");
    q = BASE; q.protocol = " usbnic.1 ,\tt." TOK "\t"; EXPECT(q, 0, "ok");
    q = BASE; q.protocol = "t.bad, usbnic.1, t." TOK; EXPECT(q, 0, "ok");   /* one entry matches */
    q = BASE; q.upgrade = "WebSocket"; EXPECT(q, 0, "ok");
    q = BASE; q.connection = "keep-alive, Upgrade"; EXPECT(q, 0, "ok");
    q = BASE; q.connection = "upgrade"; EXPECT(q, 0, "ok");
    q = BASE; q.version = "13 "; EXPECT(q, 0, "ok");
    q = BASE; q.host = "probe-44ea.local"; q.origin = "http://probe-44ea.local"; EXPECT(q, 0, "ok");
    q = BASE; q.origin = "http://probe-44ea.usb"; EXPECT(q, 0, "ok");
    q = BASE; q.origin = "http://probe.usb"; EXPECT(q, 0, "ok");
    q = BASE; q.origin = "http://PROBE-44EA.LOCAL"; EXPECT(q, 0, "ok");
    q = BASE; q.host = "10.202.28.1:80"; EXPECT(q, 0, "ok");               /* Host may carry the port */
    q = BASE; q.extra = "Sec-WebSocket-Extensions: permessage-deflate\r\nUser-Agent: x\r\n"; EXPECT(q, 0, "ok");

    /* Host */
    q = BASE; q.host = NULL; EXPECT(q, 403, "bad host");
    q = BASE; q.host = "evil.example"; EXPECT(q, 403, "bad host");
    /* an upgrade at all */
    q = BASE; q.upgrade = NULL; EXPECT(q, 400, "not an upgrade");
    q = BASE; q.upgrade = "h2c"; EXPECT(q, 400, "not an upgrade");
    q = BASE; q.upgrade = "websockets"; EXPECT(q, 400, "not an upgrade");
    q = BASE; q.connection = NULL; EXPECT(q, 400, "not an upgrade");
    q = BASE; q.connection = "keep-alive"; EXPECT(q, 400, "not an upgrade");
    q = BASE; q.connection = "upgrades"; EXPECT(q, 400, "not an upgrade");
    /* version */
    q = BASE; q.version = NULL; EXPECT(q, 426, "version");
    q = BASE; q.version = "8"; EXPECT(q, 426, "version");
    q = BASE; q.version = "130"; EXPECT(q, 426, "version");
    q = BASE; q.version = "13, 8"; EXPECT(q, 426, "version");
    /* key */
    q = BASE; q.key = NULL; EXPECT(q, 400, "bad key");
    q = BASE; q.key = "dGhlIHNhbXBsZSBub25jZQ"; EXPECT(q, 400, "bad key");
    q = BASE; q.key = "dGhlIHNhbXBsZSBub25jZQ==dGhlIHNhbXBsZSBub25jZQ=="; EXPECT(q, 400, "bad key");
    /* Origin: required, http://<this device>, nothing more */
    q = BASE; q.origin = NULL; EXPECT(q, 403, "no origin");
    q = BASE; q.origin = "null"; EXPECT(q, 403, "bad origin");
    q = BASE; q.origin = ""; EXPECT(q, 403, "bad origin");
    q = BASE; q.origin = "http://"; EXPECT(q, 403, "bad origin");
    q = BASE; q.origin = "http://evil.example"; EXPECT(q, 403, "bad origin");
    q = BASE; q.origin = "https://10.202.28.1"; EXPECT(q, 403, "bad origin");
    q = BASE; q.origin = "HTTP://10.202.28.1"; EXPECT(q, 403, "bad origin");
    q = BASE; q.origin = "http://10.202.28.1:80"; EXPECT(q, 403, "bad origin");
    q = BASE; q.origin = "http://10.202.28.1:8080"; EXPECT(q, 403, "bad origin");
    q = BASE; q.origin = "http://10.202.28.1/"; EXPECT(q, 403, "bad origin");
    q = BASE; q.origin = "http://10.202.28.1.evil.example"; EXPECT(q, 403, "bad origin");
    q = BASE; q.origin = "http://probe-44ea.local.evil.example"; EXPECT(q, 403, "bad origin");
    q = BASE; q.origin = "http://x.probe-44ea.local"; EXPECT(q, 403, "bad origin");
    /* subprotocol and token */
    q = BASE; q.protocol = NULL; EXPECT(q, 403, "no protocol");
    q = BASE; q.protocol = "t." TOK; EXPECT(q, 403, "no protocol");
    q = BASE; q.protocol = "usbnic.2, t." TOK; EXPECT(q, 403, "no protocol");
    q = BASE; q.protocol = "USBNIC.1, t." TOK; EXPECT(q, 403, "no protocol");
    q = BASE; q.protocol = "usbnic.1"; EXPECT(q, 403, "no token");
    q = BASE; q.protocol = "usbnic.1, " TOK; EXPECT(q, 403, "no token");
    q = BASE; q.protocol = "usbnic.1, T." TOK; EXPECT(q, 403, "no token");
    q = BASE; q.protocol = "usbnic.1, t."; EXPECT(q, 403, "bad token");
    q = BASE; q.protocol = "usbnic.1, t." TOK "0"; EXPECT(q, 403, "bad token");
    q = BASE; q.protocol = "usbnic.1, t.0123456789abcdef0123456789abcde"; EXPECT(q, 403, "bad token");
    q = BASE; q.protocol = "usbnic.1, t.0123456789ABCDEF0123456789ABCDEF"; EXPECT(q, 403, "bad token");
    q = BASE; q.protocol = "usbnic.1, t. " TOK; EXPECT(q, 403, "bad token");
    /* every single-character change of the token is refused */
    {
        char tok[sizeof TOK], proto[64];
        int refused = 0, tried = 0;
        for (size_t i = 0; i < sizeof TOK - 1; i++) {
            for (const char *c = "0123456789abcdefx"; *c; c++) {
                if (*c == TOK[i]) continue;
                memcpy(tok, TOK, sizeof TOK);
                tok[i] = *c;
                snprintf(proto, sizeof proto, "usbnic.1, t.%s", tok);
                q = BASE; q.protocol = proto;
                ws_hs_t r = check(&q);
                tried++;
                if (r.status == 403 && !strcmp(r.why, "bad token")) refused++;
            }
        }
        CHECK_EQ_INT(refused, tried);
        CHECK_EQ_INT(tried, 32 * 16);
    }
    /* only the first header line counts: a token in a second line is not seen */
    q = BASE; q.protocol = "usbnic.1"; q.extra = "Sec-WebSocket-Protocol: t." TOK "\r\n"; EXPECT(q, 403, "no token");
    /* a value too long for its buffer is refused, never compared cut */
    {
        char longp[300];
        snprintf(longp, sizeof longp, "usbnic.1, t." TOK ", %0200d", 0);
        q = BASE; q.protocol = longp; EXPECT(q, 400, "header too long");
        /* the longest value that fits is still read whole */
        char fit[200];
        size_t base = strlen("usbnic.1, t." TOK ", ");
        memset(fit, 'p', sizeof fit);
        memcpy(fit, "usbnic.1, t." TOK ", ", base);
        fit[158] = 0;                                  /* 158 chars in a 160-byte buffer */
        q = BASE; q.protocol = fit; EXPECT(q, 0, "ok");
        fit[158] = 'p'; fit[159] = 0;                  /* 159: no room left to tell */
        q = BASE; q.protocol = fit; EXPECT(q, 400, "header too long");
        char lo[200];
        snprintf(lo, sizeof lo, "http://%0120d", 0);
        q = BASE; q.origin = lo; EXPECT(q, 403, "bad origin");
        q = BASE; q.key = "dGhlIHNhbXBsZSBub25jZQ==        x"; EXPECT(q, 400, "bad key");
    }
    /* an empty guard token (not set yet) matches nothing: "t." must not pass */
    {
        http_guard_t e = G;
        e.token = "";
        const char *protos[] = {"usbnic.1, t.", "usbnic.1, t.,t.", "usbnic.1,t. ", "usbnic.1, t." TOK, "usbnic.1"};
        for (size_t i = 0; i < sizeof protos / sizeof protos[0]; i++) {
            char buf[512];
            int n = snprintf(buf, sizeof buf, "Host: 10.202.28.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                             "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                             "Origin: http://10.202.28.1\r\nSec-WebSocket-Protocol: %s\r\n\r\n", protos[i]);
            ws_hs_t r;
            ws_handshake_check(&e, buf, (size_t)n, &r);
            CHECK_EQ_INT(r.status, 403);
            CHECK_EQ_STR(r.why, "no token");
        }
    }

    /* checks run in the documented order: the first failing one is reported */
    q = BASE; q.host = "evil.example"; q.origin = NULL; q.protocol = NULL; EXPECT(q, 403, "bad host");
    q = BASE; q.version = "8"; q.key = NULL; EXPECT(q, 426, "version");
    q = BASE; q.key = "x"; q.origin = "http://evil.example"; EXPECT(q, 400, "bad key");
    q = BASE; q.origin = NULL; q.protocol = NULL; EXPECT(q, 403, "no origin");

    /* random requests built from good and bad parts: accepted only if every
     * part is good */
    {
        const char *hosts[] = {"10.202.28.1", "evil.example", NULL};
        const char *ups[] = {"websocket", "h2c", NULL};
        const char *conns[] = {"Upgrade", "close", NULL};
        const char *vers[] = {"13", "12", NULL};
        const char *keys[] = {"dGhlIHNhbXBsZSBub25jZQ==", "dGhlIHNhbXBsZSBub25jZR==", NULL};
        const char *origins[] = {"http://probe.usb", "http://evil.example", NULL};
        const char *protos[] = {"usbnic.1, t." TOK, "usbnic.1, t.x", "usbnic.1", NULL};
        int ok = 0, bad = 0, wrong = 0;
        for (int k = 0; k < 20000; k++) {
            int a = rand() % 3, b = rand() % 3, c = rand() % 3, d = rand() % 3, e = rand() % 3,
                f = rand() % 3, g = rand() % 4;
            req_t r = {hosts[a], ups[b], conns[c], vers[d], keys[e], origins[f], protos[g], NULL};
            ws_hs_t res = check(&r);
            bool good = !a && !b && !c && !d && !e && !f && !g;
            if (good) ok++; else bad++;
            if ((res.status == 0) != good) wrong++;
        }
        CHECK_EQ_INT(wrong, 0);
        CHECK(ok > 0 && bad > 0);
    }

    /* the 101 answer */
    {
        static const char want[] = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
            "Connection: Upgrade\r\nSec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n"
            "Sec-WebSocket-Protocol: usbnic.1\r\n\r\n";
        char out[WS_101_MAX + 8];
        memset(out, 0x55, sizeof out);
        size_t n = ws_101(out, WS_101_MAX, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
        CHECK_EQ_INT(n, sizeof want - 1);
        CHECK(memcmp(out, want, n) == 0);
        CHECK_EQ_INT((unsigned char)out[n], 0x55);              /* nothing past it */
        CHECK(n <= WS_101_MAX);
        CHECK_EQ_INT(ws_101(out, n, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="), n);     /* exact fit */
        CHECK_EQ_INT(ws_101(out, n - 1, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="), 0);
        CHECK(strstr(want, TOK) == NULL);
    }

    UTEST_MAIN_END();
}
