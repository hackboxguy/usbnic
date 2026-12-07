/* SPDX-License-Identifier: Apache-2.0 */
/* core/http/http_resp.c: the response head, byte for byte the same as the
 * snprintf it replaced (kept below as the reference), and where it no longer
 * fits. */
#include <stdio.h>
#include <stdlib.h>

#include "http_resp.h"
#include "utest.h"

/* ---- the reference: start_response()'s format before http_resp.c, verbatim ---- */
#define SEC_HEADERS "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n" \
                    "X-Frame-Options: DENY\r\nContent-Security-Policy: frame-ancestors 'none'\r\n"
#define PAGE_CSP(conn) "Content-Security-Policy: default-src 'self'; connect-src " conn "; img-src 'self' data:; " \
                       "base-uri 'none'; form-action 'none'\r\n"
#define APP_CSP     PAGE_CSP("'self'")
#define SYSTEM_CSP  PAGE_CSP("*")
#define HEAD_500    "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n" SEC_HEADERS \
                    "Connection: close\r\n\r\n"

static int old_head(char *out, size_t max, int status, const char *ctype, uint32_t len,
                    const char *path, bool keep_alive) {
    return snprintf(out, max,
                    "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\n" SEC_HEADERS
                    "%s%sConnection: %s\r\n\r\n",
                    status, http_reason(status), ctype, (unsigned long)len,
                    status == 405 ? "Allow: GET, POST\r\n" : status == 426 ? "Sec-WebSocket-Version: 13\r\n" : "",
                    strncmp(ctype, "text/html", 9) != 0 ? ""
                    : strcmp(path, "/system") == 0 || strcmp(path, "/system.html") == 0 ? SYSTEM_CSP
                    : APP_CSP,
                    keep_alive ? "keep-alive" : "close");
}

static int diffs;

static void one(size_t max, int status, const char *ctype, uint32_t len, const char *path, bool ka) {
    char *a = malloc(max ? max : 1), b[1200];    /* exact size: ASan sees an overrun */
    size_t n = http_resp_head(a, max, status, ctype, len, path, ka);
    int m = old_head(b, sizeof b, status, ctype, len, path, ka);
    bool old_fits = m > 0 && (size_t)m < max;   /* what start_response() accepted */
    bool same = old_fits ? n == (size_t)m && memcmp(a, b, n) == 0 : n == 0;
    if (!same && diffs++ < 5)
        fprintf(stderr, "max %zu status %d ctype '%s' len %u path '%s' ka %d: new %zu old %d%s\n",
                max, status, ctype, (unsigned)len, path, ka, n, m, old_fits ? " (fits)" : "");
    utest_checks++;
    if (!same) utest_failures++;
    free(a);
}

int main(void) {
    char h[400];

    /* goldens */
    size_t n = http_resp_head(h, sizeof h, 200, "application/json", 2481, "/api/info", false);
    static const char info[] = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 2481\r\n"
        "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\n"
        "Content-Security-Policy: frame-ancestors 'none'\r\nConnection: close\r\n\r\n";
    CHECK_EQ_INT(n, sizeof info - 1);
    CHECK(n == sizeof info - 1 && memcmp(h, info, n) == 0);

    n = http_resp_head(h, sizeof h, 405, "application/json", 0, "/x", true);
    static const char e405[] = "HTTP/1.1 405 Method Not Allowed\r\nContent-Type: application/json\r\n"
        "Content-Length: 0\r\n" SEC_HEADERS "Allow: GET, POST\r\nConnection: keep-alive\r\n\r\n";
    CHECK(n == sizeof e405 - 1 && memcmp(h, e405, n) == 0);

    n = http_resp_head(h, sizeof h, 426, "application/json", 0, "/api/ws", false);
    static const char e426[] = "HTTP/1.1 426 Upgrade Required\r\nContent-Type: application/json\r\n"
        "Content-Length: 0\r\n" SEC_HEADERS "Sec-WebSocket-Version: 13\r\nConnection: close\r\n\r\n";
    CHECK(n == sizeof e426 - 1 && memcmp(h, e426, n) == 0);

    n = http_resp_head(h, sizeof h, 200, "text/html; charset=utf-8", 4294967295u, "/system", true);
    static const char sys[] = "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
        "Content-Length: 4294967295\r\n" SEC_HEADERS
        "Content-Security-Policy: default-src 'self'; connect-src *; img-src 'self' data:; "
        "base-uri 'none'; form-action 'none'\r\nConnection: keep-alive\r\n\r\n";
    CHECK(n == sizeof sys - 1 && memcmp(h, sys, n) == 0);

    n = http_resp_head(h, sizeof h, 200, "text/html", 5, "/", false);
    CHECK(n > 0 && memmem(h, n, "connect-src 'self';", 19) != NULL);
    CHECK(sizeof HTTP_HEAD_500 == sizeof HEAD_500 && memcmp(HTTP_HEAD_500, HEAD_500, sizeof HEAD_500) == 0);

    /* fit edge: exactly max - 1 bytes fits, max bytes does not */
    n = http_resp_head(h, sizeof h, 200, "application/json", 2481, "/api/info", false);
    CHECK_EQ_INT(http_resp_head(h, n + 1, 200, "application/json", 2481, "/api/info", false), n);
    CHECK_EQ_INT(http_resp_head(h, n, 200, "application/json", 2481, "/api/info", false), 0);
    CHECK_EQ_INT(http_resp_head(h, 0, 200, "a", 0, "/", false), 0);

    /* differential against the snprintf format */
    static const int st[] = {200, 400, 403, 404, 405, 411, 413, 414, 426, 431, 500, 501, 503, 505,
                             0, 1, 99, 204, 999, 1000, 12345, -1, -404, 2147483647, -2147483647 - 1};
    static const char *ct[] = {"application/json", "text/plain", "text/html", "text/html; charset=utf-8",
                               "text/htm", "TEXT/HTML", "text/html5", "", "application/octet-stream",
                               "image/svg+xml", "text/css", "application/javascript"};
    static const char *pa[] = {"/", "/system", "/system.html", "/systemx", "/System", "/api/info", ""};
    static const uint32_t ln[] = {0, 1, 9, 10, 99, 100, 2481, 65535, 1000000, 4294967295u};
    for (size_t a = 0; a < sizeof st / sizeof st[0]; a++)
        for (size_t b = 0; b < sizeof ct / sizeof ct[0]; b++)
            for (size_t c = 0; c < sizeof pa / sizeof pa[0]; c++)
                for (size_t d = 0; d < sizeof ln / sizeof ln[0]; d++)
                    for (int ka = 0; ka < 2; ka++) one(400, st[a], ct[b], ln[d], pa[c], ka);
    /* long content types and every buffer size around the edge */
    char longct[600];
    srand(5);
    for (int it = 0; it < 20000; it++) {
        size_t l = (size_t)rand() % 500;
        memcpy(longct, rand() % 2 ? "text/html" : "applicati", 9);
        for (size_t i = 9; i < l; i++) longct[i] = (char)('a' + rand() % 26);
        longct[l < 9 ? 9 : l] = 0;
        if (rand() % 3 == 0) longct[rand() % 9] = 0;
        size_t max = rand() % 2 ? 400 : (size_t)rand() % 700;
        one(max, st[rand() % (int)(sizeof st / sizeof st[0])], longct, ln[rand() % 10],
            pa[rand() % 7], rand() % 2);
    }
    CHECK_EQ_INT(diffs, 0);
    UTEST_MAIN_END();
}
