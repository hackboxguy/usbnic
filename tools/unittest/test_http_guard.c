/* SPDX-License-Identifier: Apache-2.0 */
/* core/http/http_guard.c: header lookup and the token/Host/Origin verdict. */
#include <stdlib.h>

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
    UTEST_MAIN_END();
}
