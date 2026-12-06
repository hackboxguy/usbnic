/* SPDX-License-Identifier: Apache-2.0 */
#include "tcp_guard.h"

/* every request method a browser can send (fetch() refuses CONNECT and
 * TRACE, a form only sends GET and POST; the rest costs nothing), and the
 * HTTP/2 connection preface "PRI * HTTP/2.0" */
static const char *const methods[] = {
    "GET ", "POST ", "PUT ", "HEAD ", "OPTIONS ", "DELETE ", "PATCH ", "CONNECT ", "TRACE ", "PRI ",
};

static uint8_t up(uint8_t c) { return c >= 'a' && c <= 'z' ? (uint8_t)(c - 32) : c; }

tcp_prefix_t tcp_http_prefix(const uint8_t *p, size_t n) {
    tcp_prefix_t r = TCP_PREFIX_OK;
    for (size_t m = 0; m < sizeof methods / sizeof methods[0]; m++) {
        const char *s = methods[m];
        size_t i = 0;
        while (s[i] && i < n && up(p[i]) == (uint8_t)s[i]) i++;
        if (!s[i]) return TCP_PREFIX_HTTP;          /* the whole method and its space */
        if (i == n) r = TCP_PREFIX_MORE;            /* all of p matches so far */
    }
    return r;
}
