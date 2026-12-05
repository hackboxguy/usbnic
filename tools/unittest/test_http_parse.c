/* SPDX-License-Identifier: Apache-2.0 */
/* core/http/http_parse.c: request-head parser of the HTTP server. */
#include <stdlib.h>

#include "http_parse.h"
#include "utest.h"

static int parse(const char *s, http_head_t *h) {
    size_t n = strlen(s);
    char *b = malloc(n ? n : 1);                /* exact size: ASan checks bounds */
    memcpy(b, s, n);
    size_t end = http_head_end(b, n);
    int rc = end ? http_parse_head(b, end, h) : -1;
    free(b);
    return rc;
}

int main(void) {
    http_head_t h;
    char v[32];

    /* end of head */
    CHECK_EQ_INT(http_head_end("GET / HTTP/1.1\r\nHost: a\r\n\r\nBODY", 31), 27);
    CHECK_EQ_INT(http_head_end("GET / HTTP/1.1\nHost: a\n\nBODY", 28), 24);
    CHECK_EQ_INT(http_head_end("GET / HTTP/1.1\r\nHost: a\r\n", 25), 0);
    CHECK_EQ_INT(http_head_end("GET / HTTP/1.1\r\nHost: a\r\n\r", 26), 0);
    CHECK_EQ_INT(http_head_end("", 0), 0);

    /* typical requests */
    CHECK_EQ_INT(parse("GET /api/source?kb=2048&x=1 HTTP/1.1\r\nHost: 192.168.7.1\r\n\r\n", &h), 0);
    CHECK_EQ_INT(h.method, HTTP_M_GET);
    CHECK_EQ_STR(h.path, "/api/source");
    CHECK_EQ_STR(h.query, "kb=2048&x=1");
    CHECK(h.http11); CHECK(h.keep_alive); CHECK(!h.has_len);
    CHECK(http_query_param(h.query, "kb", v, sizeof v)); CHECK_EQ_STR(v, "2048");
    CHECK(http_query_param(h.query, "x", v, sizeof v)); CHECK_EQ_STR(v, "1");
    CHECK(!http_query_param(h.query, "k", v, sizeof v));
    CHECK(!http_query_param(h.query, "kb2", v, sizeof v));
    CHECK(!http_query_param("", "kb", v, sizeof v));
    CHECK(http_query_param("work=", "work", v, sizeof v)); CHECK_EQ_STR(v, "");
    /* a value that does not fit is reported (-1, out ""), never truncated */
    {
        char s8[8];
        CHECK_EQ_INT(http_query_param("a=1234567&b=2", "a", s8, sizeof s8), 1); CHECK_EQ_STR(s8, "1234567");
        CHECK_EQ_INT(http_query_param("a=12345678&b=2", "a", s8, sizeof s8), -1); CHECK_EQ_STR(s8, "");
        CHECK_EQ_INT(http_query_param("count=0000000000000000005", "count", s8, sizeof s8), -1);
        CHECK_EQ_STR(s8, "");
        CHECK_EQ_INT(http_query_param("a=12345678&b=2", "b", s8, sizeof s8), 1); CHECK_EQ_STR(s8, "2");
        CHECK_EQ_INT(http_query_param("a=12345678", "c", s8, sizeof s8), 0);
        char s1[1];
        CHECK_EQ_INT(http_query_param("a=", "a", s1, sizeof s1), 1); CHECK_EQ_STR(s1, "");
        CHECK_EQ_INT(http_query_param("a=x", "a", s1, sizeof s1), -1); CHECK_EQ_STR(s1, "");
    }

    CHECK_EQ_INT(parse("POST /api/sink HTTP/1.1\r\nhost: x\r\ncontent-length: 2097152\r\nConnection: close\r\n\r\n", &h), 0);
    CHECK_EQ_INT(h.method, HTTP_M_POST);
    CHECK(h.has_len); CHECK_EQ_INT(h.content_len, 2097152);
    CHECK(!h.keep_alive);
    CHECK_EQ_INT(parse("GET / HTTP/1.0\r\n\r\n", &h), 0);
    CHECK(!h.http11); CHECK(!h.keep_alive);
    CHECK_EQ_STR(h.path, "/"); CHECK_EQ_STR(h.query, "");
    CHECK_EQ_INT(parse("GET / HTTP/1.0\r\nConnection: Keep-Alive\r\n\r\n", &h), 0);
    CHECK(h.keep_alive);
    CHECK_EQ_INT(parse("GET / HTTP/1.1\r\nConnection: Upgrade, close\r\n\r\n", &h), 0);
    CHECK(!h.keep_alive);
    CHECK_EQ_INT(parse("OPTIONS /api/x HTTP/1.1\r\n\r\n", &h), 0); CHECK_EQ_INT(h.method, HTTP_M_OPTIONS);
    CHECK_EQ_INT(parse("PUT /api/x HTTP/1.1\r\n\r\n", &h), 0); CHECK_EQ_INT(h.method, HTTP_M_OTHER);
    CHECK_EQ_INT(parse("GETX / HTTP/1.1\r\n\r\n", &h), 0); CHECK_EQ_INT(h.method, HTTP_M_OTHER);
    CHECK_EQ_INT(parse("POST /x HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n", &h), 0); CHECK(h.chunked);

    /* malformed */
    CHECK_EQ_INT(parse("GET /\r\n\r\n", &h), 400);
    CHECK_EQ_INT(parse("GET  / HTTP/1.1\r\n\r\n", &h), 400);
    CHECK_EQ_INT(parse(" / HTTP/1.1\r\n\r\n", &h), 400);
    CHECK_EQ_INT(parse("GET / HTTP/1.1 x\r\n\r\n", &h), 400);
    CHECK_EQ_INT(parse("GET http://evil/ HTTP/1.1\r\n\r\n", &h), 400);        /* absolute-form */
    CHECK_EQ_INT(parse("GET * HTTP/1.1\r\n\r\n", &h), 400);
    CHECK_EQ_INT(parse("GET / HTTP/2.0\r\n\r\n", &h), 505);
    CHECK_EQ_INT(parse("GET / FTP/1.0\r\n\r\n", &h), 400);
    CHECK_EQ_INT(parse("GET /a\tb HTTP/1.1\r\n\r\n", &h), 400);
    CHECK_EQ_INT(parse("GET / HTTP/1.1\r\nNoColon\r\n\r\n", &h), 400);
    CHECK_EQ_INT(parse("GET / HTTP/1.1\r\n: value\r\n\r\n", &h), 400);
    CHECK_EQ_INT(parse("GET / HTTP/1.1\r\n folded: x\r\n\r\n", &h), 400);
    CHECK_EQ_INT(parse("POST / HTTP/1.1\r\nContent-Length: -1\r\n\r\n", &h), 400);
    CHECK_EQ_INT(parse("POST / HTTP/1.1\r\nContent-Length: 12abc\r\n\r\n", &h), 400);
    CHECK_EQ_INT(parse("POST / HTTP/1.1\r\nContent-Length: \r\n\r\n", &h), 400);
    CHECK_EQ_INT(parse("POST / HTTP/1.1\r\nContent-Length: 4294967296\r\n\r\n", &h), 400);
    CHECK_EQ_INT(parse("POST / HTTP/1.1\r\nContent-Length: 4294967295\r\n\r\n", &h), 0);
    CHECK_EQ_INT(parse("POST / HTTP/1.1\r\nContent-Length: 1\r\ncontent-length: 1\r\n\r\n", &h), 400);

    /* limits */
    char big[400];
    snprintf(big, sizeof big, "GET /%095d HTTP/1.1\r\n\r\n", 0);              /* path 96 chars */
    CHECK_EQ_INT(parse(big, &h), 414);
    snprintf(big, sizeof big, "GET /%094d HTTP/1.1\r\n\r\n", 0);              /* 95 fits */
    CHECK_EQ_INT(parse(big, &h), 0); CHECK_EQ_INT((int)strlen(h.path), 95);
    snprintf(big, sizeof big, "GET /?%096d HTTP/1.1\r\n\r\n", 0);
    CHECK_EQ_INT(parse(big, &h), 414);

    /* random mutations and truncations of a valid head (ASan) */
    const char *ok = "POST /api/sink?work=0 HTTP/1.1\r\nHost: 192.168.7.1\r\nContent-Length: 10\r\n"
                     "Connection: keep-alive\r\nX-Probe-Token: 0123\r\n\r\n";
    size_t n = strlen(ok);
    srand(4);
    for (int it = 0; it < 200000; it++) {
        char *b = malloc(n);
        memcpy(b, ok, n);
        for (int k = rand() % 4; k > 0; k--) b[rand() % n] = (char)(rand() % 3 ? rand() : "\r\n :?/"[rand() % 6]);
        size_t l = rand() % 4 ? n : (size_t)rand() % n;
        size_t end = http_head_end(b, l);
        CHECK(end <= l);
        if (end) {
            int rc = http_parse_head(b, end, &h);
            if (rc == 0) {
                CHECK(h.path[0] == '/');
                CHECK(strlen(h.path) < HTTP_PATH_MAX && strlen(h.query) < HTTP_QUERY_MAX);
            }
            http_query_param(h.query, "work", v, sizeof v);
        }
        free(b);
    }
    UTEST_MAIN_END();
}
