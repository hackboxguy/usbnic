/* SPDX-License-Identifier: Apache-2.0 */
/* core/http/http_guard.c: header lookup and the token/Host/Origin verdict. */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>

#include "http_guard.h"
#include "utest.h"

#define TOK "0123456789abcdef0123456789abcdef"

static const http_guard_t G = {
    .ip = "192.168.7.1", .hostname = "fpga-probe-44ea", .alias = "probe.usb",
    .token_header = "X-Probe-Token", .token = TOK,
};

static int verdict(const char *req, char *why) {
    size_t n = strlen(req);
    char *h = malloc(n ? n : 1);            /* not NUL-terminated: ASan checks bounds */
    memcpy(h, req, n);
    int r = http_csrf_verdict(&G, h, n, why, 32);
    free(h);
    return r;
}

/* The implementations before the printf/strncasecmp-free ones, kept as the
 * reference: the new ones must give the same answer for every input. */
static bool old_get_header(const char *hdrs, size_t len, const char *name, char *out, size_t outmax) {
    size_t nl = strlen(name);
    const char *p = hdrs, *end = hdrs + len;
    while (p < end) {
        const char *eol = p;
        while (eol < end && *eol != '\r' && *eol != '\n' && *eol) eol++;
        if ((size_t)(eol - p) > nl && p[nl] == ':' && strncasecmp(p, name, nl) == 0) {
            const char *v = p + nl + 1;
            while (v < eol && *v == ' ') v++;
            size_t n = (size_t)(eol - v);
            if (n >= outmax) n = outmax - 1;
            memcpy(out, v, n);
            out[n] = 0;
            return true;
        }
        p = eol;
        while (p < end && (*p == '\r' || *p == '\n')) p++;
        if (p < end && *p == 0) break;
    }
    return false;
}

static bool old_host_allowed(const http_guard_t *g, const char *h) {
    char host[64], name[48];
    snprintf(host, sizeof host, "%s", h);
    char *colon = strchr(host, ':');
    if (colon) *colon = 0;
    for (char *c = host; *c; c++) *c = (char)tolower((unsigned char)*c);
    if (strcmp(host, g->ip) == 0 || strcmp(host, g->alias) == 0) return true;
    snprintf(name, sizeof name, "%s.local", g->hostname);
    if (strcmp(host, name) == 0) return true;
    snprintf(name, sizeof name, "%s.usb", g->hostname);
    return strcmp(host, name) == 0;
}

/* a random variation of s: case flips, a byte changed, inserted, cut, :port */
static void mutate(char *out, size_t max, const char *s) {
    size_t n = 0;
    for (const char *c = s; *c && n < max - 1; c++) {
        int r = rand() % 40;
        if (r == 0) continue;                                    /* drop */
        out[n++] = r == 1 ? (char)(rand() % 256) : r < 8 ? (char)toupper((unsigned char)*c) : *c;
        if (r == 2 && n < max - 1) out[n++] = (char)(32 + rand() % 95);   /* insert */
    }
    if (rand() % 4 == 0) n = n ? (size_t)rand() % n : 0;         /* cut */
    if (rand() % 4 == 0) n += (size_t)snprintf(out + n, max - n, ":%d", rand() % 70000);
    if (n >= max) n = max - 1;
    out[n] = 0;
}

#define REQ(hdrs) "POST /api/csrf-check HTTP/1.1\r\n" hdrs "Content-Length: 1\r\n\r\n"

int main(void) {
    char v[64], why[32];
    const char *r = "GET / HTTP/1.1\r\nHost: a.b\r\nX-Thing:   spaced value\r\nhost2: nope\r\n\r\n";

    /* header lookup */
    CHECK(http_get_header(r, strlen(r), "Host", v, sizeof v)); CHECK_EQ_STR(v, "a.b");
    CHECK(http_get_header(r, strlen(r), "HOST", v, sizeof v)); CHECK_EQ_STR(v, "a.b");
    CHECK(http_get_header(r, strlen(r), "x-thing", v, sizeof v)); CHECK_EQ_STR(v, "spaced value");
    CHECK(!http_get_header(r, strlen(r), "Origin", v, sizeof v));
    CHECK(!http_get_header(r, strlen(r), "Hos", v, sizeof v));       /* prefix is not a match */
    CHECK(http_get_header(r, strlen(r), "X-Thing", v, 4)); CHECK_EQ_STR(v, "spa");   /* truncated */
    CHECK(!http_get_header(r, 20, "X-Thing", v, sizeof v));         /* outside len */
    const char *nul = "GET / HTTP/1.1\r\n\0Host: hidden\r\n";
    CHECK(!http_get_header(nul, 32, "Host", v, sizeof v));          /* stops at NUL */
    const char *lf = "GET / HTTP/1.1\nHost: lf.only\n\n";
    CHECK(http_get_header(lf, strlen(lf), "Host", v, sizeof v)); CHECK_EQ_STR(v, "lf.only");

    /* Host allow-list */
    CHECK(http_host_allowed(&G, "192.168.7.1"));
    CHECK(http_host_allowed(&G, "192.168.7.1:80"));
    CHECK(http_host_allowed(&G, "probe.usb"));
    CHECK(http_host_allowed(&G, "FPGA-PROBE-44EA.local"));
    CHECK(http_host_allowed(&G, "fpga-probe-44ea.usb:8080"));
    CHECK(!http_host_allowed(&G, "192.168.7.10"));
    CHECK(!http_host_allowed(&G, "192.168.7.1.evil.example"));
    CHECK(!http_host_allowed(&G, "fpga-probe-44ea.local.evil"));
    CHECK(!http_host_allowed(&G, "fpga-probe-44ea"));
    CHECK(!http_host_allowed(&G, ""));
    char longhost[300];
    memset(longhost, 'a', sizeof longhost - 1); longhost[sizeof longhost - 1] = 0;
    CHECK(!http_host_allowed(&G, longhost));
    memcpy(longhost, "probe.usb", 9);                               /* truncation must not create a match */
    CHECK(!http_host_allowed(&G, longhost));

    /* the verdict */
    CHECK(verdict(REQ("Host: 192.168.7.1\r\nX-Probe-Token: " TOK "\r\n"), why)); CHECK_EQ_STR(why, "ok");
    CHECK(verdict(REQ("Host: probe.usb\r\nx-probe-token: " TOK "\r\nOrigin: http://probe.usb\r\n"), why));
    CHECK(verdict(REQ("Host: 192.168.7.1\r\nX-Probe-Token: " TOK "\r\nOrigin: http://fpga-probe-44ea.local\r\n"), why));
    CHECK(!verdict(REQ("Host: 192.168.7.1\r\n"), why)); CHECK_EQ_STR(why, "no token");
    CHECK(!verdict(REQ("Host: 192.168.7.1\r\nX-Probe-Token: deadbeef\r\n"), why)); CHECK_EQ_STR(why, "bad token");
    CHECK(!verdict(REQ("Host: 192.168.7.1\r\nX-Probe-Token: " TOK "0\r\n"), why)); CHECK_EQ_STR(why, "bad token");
    CHECK(!verdict(REQ("Host: 192.168.7.1\r\nX-Probe-Token: 0123456789abcdef\r\n"), why));
    CHECK(!verdict(REQ("Host: 192.168.7.1\r\nX-Probe-Token: \r\n"), why));
    CHECK(!verdict(REQ("X-Probe-Token: " TOK "\r\n"), why)); CHECK_EQ_STR(why, "bad host");
    CHECK(!verdict(REQ("Host: evil.example\r\nX-Probe-Token: " TOK "\r\n"), why)); CHECK_EQ_STR(why, "bad host");
    CHECK(!verdict(REQ("Host: 192.168.7.1\r\nX-Probe-Token: " TOK "\r\nOrigin: http://evil.example\r\n"), why));
    CHECK_EQ_STR(why, "bad origin");
    CHECK(!verdict(REQ("Host: 192.168.7.1\r\nX-Probe-Token: " TOK "\r\nOrigin: https://192.168.7.1\r\n"), why));
    CHECK(!verdict(REQ("Host: 192.168.7.1\r\nX-Probe-Token: " TOK "\r\nOrigin: null\r\n"), why));
    CHECK(!verdict(REQ("Host: 192.168.7.1\r\nX-Probe-Token: " TOK "\r\nOrigin: http://\r\n"), why));
    CHECK(!verdict("", why));

    /* random truncations and byte flips of a valid request (ASan) */
    const char *ok = REQ("Host: 192.168.7.1\r\nX-Probe-Token: " TOK "\r\nOrigin: http://probe.usb\r\n");
    size_t n = strlen(ok);
    srand(3);
    for (int it = 0; it < 100000; it++) {
        char *h = malloc(n);
        memcpy(h, ok, n);
        for (int k = rand() % 3; k > 0; k--) h[rand() % n] = (char)rand();
        size_t l = rand() % 4 ? n : (size_t)rand() % n;
        http_csrf_verdict(&G, h, l, why, sizeof why);
        free(h);
    }

    /* http_ci_eq: ASCII letters only fold */
    CHECK(http_ci_eq("Content-Length", "content-LENGTH", 14));
    CHECK(!http_ci_eq("Content-Lengtx", "content-length", 14));
    CHECK(!http_ci_eq("\xc4", "\xe4", 1));                         /* not Latin-1 */
    CHECK(!http_ci_eq("@", "`", 1) && !http_ci_eq("[", "{", 1));     /* around the letters */
    CHECK(http_ci_eq("abc", "xyz", 0));

    /* differential: new Host check and header lookup == the old ones */
    static const http_guard_t LONG = {   /* hostname so long that "<h>.local" is cut at 47 */
        .ip = "10.202.28.1", .hostname = "a-very-long-device-host-name-for-the-cut-test-x",
        .alias = "tapster.usb", .token_header = "X-Usbnic-Token", .token = TOK,
    };
    const http_guard_t *gs[] = {&G, &LONG};
    const char *seeds[] = {"192.168.7.1", "probe.usb", "fpga-probe-44ea.local", "fpga-probe-44ea.usb",
                           "10.202.28.1", "tapster.usb", "a-very-long-device-host-name-for-the-cut-test-x.local",
                           "a-very-long-device-host-name-for-the-cut-test-x.usb",
                           "a-very-long-device-host-name-for-the-cut-test-x.l",
                           "a-very-long-device-host-name-for-the-cut-test-x", "", ":"};
    int diff = 0, allowed = 0;
    srand(11);
    for (int it = 0; it < 400000; it++) {
        char h[120];
        const char *seed = seeds[rand() % (int)(sizeof seeds / sizeof seeds[0])];
        if (it < (int)(sizeof seeds / sizeof seeds[0])) snprintf(h, sizeof h, "%s", seeds[it]);
        else mutate(h, (size_t)(rand() % 2 ? 70 : sizeof h), seed);
        for (int k = 0; k < 2; k++) {
            bool a = http_host_allowed(gs[k], h), b = old_host_allowed(gs[k], h);
            allowed += a;
            if (a != b && diff++ < 5) fprintf(stderr, "host '%s' guard %d: new %d old %d\n", h, k, a, b);
        }
        char req[200], v1[96], v2[96];
        int rn = snprintf(req, sizeof req, "%s: %s\r\n%s:%s\r\n\r\n", rand() % 2 ? "Host" : "hOsT", h,
                          rand() % 2 ? "Connection" : "x-c", seed);
        size_t rl = (size_t)(rand() % 3 ? rn : rand() % (rn + 1));
        const char *names[] = {"Host", "HOST", "connection", "Content-Length", "x-C", "h"};
        const char *nm = names[rand() % 6];
        size_t om = (size_t)(1 + rand() % 96);
        bool a = http_get_header(req, rl, nm, v1, om), b = old_get_header(req, rl, nm, v2, om);
        if ((a != b || (a && strcmp(v1, v2) != 0)) && diff++ < 5)
            fprintf(stderr, "header %s in '%.*s': new %d '%s' old %d '%s'\n", nm, (int)rl, req, a, v1, b, v2);
    }
    CHECK_EQ_INT(diff, 0);
    CHECK(allowed > 1000);                                          /* the matches were exercised too */
    UTEST_MAIN_END();
}
