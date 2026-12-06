/* SPDX-License-Identifier: Apache-2.0 */
/* core/net/tcp_guard.c: the HTTP-prefix check of raw TCP services. */
#include <stdlib.h>
#include <string.h>

#include "tcp_guard.h"
#include "utest.h"

/* the verdict for the first n bytes of s, from an exact-size heap copy
 * (ASan checks that nothing past n is read) */
static int v(const char *s, size_t n) {
    uint8_t *b = malloc(n ? n : 1);
    memcpy(b, s, n);
    int r = tcp_http_prefix(b, n);
    free(b);
    return r;
}
#define V(s) v(s, strlen(s))

int main(void) {
    const char *http[] = {
        "GET / HTTP/1.1\r\n", "POST /x HTTP/1.1\r\n", "PUT ", "HEAD ", "OPTIONS * HTTP/1.1",
        "DELETE ", "PATCH ", "CONNECT a:1 HTTP/1.1", "TRACE ", "PRI * HTTP/2.0\r\n", "post / HTTP/1.0",
        "Get ",
    };
    for (size_t i = 0; i < sizeof http / sizeof http[0]; i++) {
        const char *s = http[i];
        CHECK_EQ_INT(V(s), TCP_PREFIX_HTTP);
        /* every shorter prefix up to the space is undecided, never OK */
        size_t sp = strchr(s, ' ') - s;
        for (size_t n = 0; n <= sp; n++) CHECK_EQ_INT(v(s, n), TCP_PREFIX_MORE);
    }
    /* slcan, XVC and other line protocols pass at the first byte that no
     * method continues with */
    CHECK_EQ_INT(V("O\r"), TCP_PREFIX_OK);
    CHECK_EQ_INT(V("C\r"), TCP_PREFIX_OK);
    CHECK_EQ_INT(V("S6\r"), TCP_PREFIX_OK);
    CHECK_EQ_INT(V("t1232AABB\r"), TCP_PREFIX_OK);
    CHECK_EQ_INT(V("T"), TCP_PREFIX_MORE);           /* could still be TRACE */
    CHECK_EQ_INT(V("T1"), TCP_PREFIX_OK);
    CHECK_EQ_INT(V("V\r"), TCP_PREFIX_OK);
    /* slcan's single letters that start a method: undecided until the CR */
    CHECK_EQ_INT(V("O"), TCP_PREFIX_MORE);           /* OPTIONS */
    CHECK_EQ_INT(V("C"), TCP_PREFIX_MORE);           /* CONNECT */
    CHECK_EQ_INT(V("L\r"), TCP_PREFIX_OK);
    CHECK_EQ_INT(V("P\r"), TCP_PREFIX_OK);
    CHECK_EQ_INT(V("\r"), TCP_PREFIX_OK);           /* python-can's empty data-bitrate command */
    CHECK_EQ_INT(V("getinfo:"), TCP_PREFIX_OK);     /* XVC: "GET" then 'i', not ' ' */
    CHECK_EQ_INT(V("shift:"), TCP_PREFIX_OK);
    CHECK_EQ_INT(V("PING\n"), TCP_PREFIX_OK);
    CHECK_EQ_INT(V("P"), TCP_PREFIX_MORE);
    CHECK_EQ_INT(V("PO"), TCP_PREFIX_MORE);
    CHECK_EQ_INT(V("POS"), TCP_PREFIX_MORE);
    CHECK_EQ_INT(V("POSX"), TCP_PREFIX_OK);
    CHECK_EQ_INT(V("GET\r\n"), TCP_PREFIX_OK);      /* no space after the method */
    CHECK_EQ_INT(V("GETX"), TCP_PREFIX_OK);
    CHECK_EQ_INT(V(" GET /"), TCP_PREFIX_OK);       /* browsers never send leading space */
    CHECK_EQ_INT(v("\x00\x01\x02", 3), TCP_PREFIX_OK);
    CHECK_EQ_INT(v("\x00", 1), TCP_PREFIX_OK);
    CHECK_EQ_INT(v("", 0), TCP_PREFIX_MORE);
    /* bytes after the decision do not matter */
    CHECK_EQ_INT(V("OPTIONS\t"), TCP_PREFIX_OK);
    CHECK_EQ_INT(V("hello world, a long first line"), TCP_PREFIX_OK);
    UTEST_MAIN_END();
}
