/* SPDX-License-Identifier: Apache-2.0 */
#include "http_parse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "http_guard.h"

size_t http_head_end(const char *buf, size_t len) {
    for (size_t i = 0; i + 1 < len; i++) {
        if (buf[i] != '\n') continue;
        if (buf[i + 1] == '\n') return i + 2;                       /* LF LF */
        if (buf[i + 1] == '\r' && i + 2 < len && buf[i + 2] == '\n') return i + 3;
    }
    return 0;
}

static bool token_eq(const char *p, size_t n, const char *s) {
    return strlen(s) == n && strncmp(p, s, n) == 0;
}

/* comma-separated header value contains token (case-insensitive) */
static bool has_token(const char *v, const char *tok) {
    size_t tl = strlen(tok);
    for (const char *p = v; *p;) {
        while (*p == ' ' || *p == ',' || *p == '\t') p++;
        const char *e = p;
        while (*e && *e != ',') e++;
        const char *t = e;
        while (t > p && (t[-1] == ' ' || t[-1] == '\t')) t--;
        if ((size_t)(t - p) == tl && strncasecmp(p, tok, tl) == 0) return true;
        p = e;
    }
    return false;
}

int http_parse_head(const char *buf, size_t head_len, http_head_t *h) {
    memset(h, 0, sizeof *h);
    h->head_len = head_len;

    /* request line: METHOD SP target SP HTTP/1.x */
    const char *end = buf + head_len, *p = buf;
    const char *eol = memchr(p, '\n', (size_t)(end - p));
    if (!eol) return 400;
    const char *le = eol;
    if (le > p && le[-1] == '\r') le--;
    const char *sp1 = memchr(p, ' ', (size_t)(le - p));
    if (!sp1 || sp1 == p) return 400;
    const char *tgt = sp1 + 1;
    const char *sp2 = memchr(tgt, ' ', (size_t)(le - tgt));
    if (!sp2 || sp2 == tgt) return 400;
    const char *ver = sp2 + 1;
    if (memchr(ver, ' ', (size_t)(le - ver))) return 400;

    size_t ml = (size_t)(sp1 - p);
    h->method = token_eq(p, ml, "GET") ? HTTP_M_GET : token_eq(p, ml, "POST") ? HTTP_M_POST
              : token_eq(p, ml, "HEAD") ? HTTP_M_HEAD : token_eq(p, ml, "OPTIONS") ? HTTP_M_OPTIONS
              : HTTP_M_OTHER;

    size_t vl = (size_t)(le - ver);
    if (token_eq(ver, vl, "HTTP/1.1")) h->http11 = true;
    else if (!token_eq(ver, vl, "HTTP/1.0")) return (vl >= 5 && strncmp(ver, "HTTP/", 5) == 0) ? 505 : 400;

    /* origin-form target only: /path[?query] */
    if (*tgt != '/') return 400;
    const char *q = memchr(tgt, '?', (size_t)(sp2 - tgt));
    const char *pe = q ? q : sp2;
    if ((size_t)(pe - tgt) >= sizeof h->path) return 414;
    memcpy(h->path, tgt, (size_t)(pe - tgt));
    if (q) {
        size_t n = (size_t)(sp2 - q - 1);
        if (n >= sizeof h->query) return 414;
        memcpy(h->query, q + 1, n);
    }
    for (const char *c = tgt; c < sp2; c++)
        if ((unsigned char)*c <= 0x20 || *c == 0x7F) return 400;

    /* headers */
    char v[64];
    h->keep_alive = h->http11;
    if (http_get_header(eol + 1, (size_t)(end - eol - 1), "Connection", v, sizeof v)) {
        if (has_token(v, "close")) h->keep_alive = false;
        else if (has_token(v, "keep-alive")) h->keep_alive = true;
    }
    if (http_get_header(eol + 1, (size_t)(end - eol - 1), "Transfer-Encoding", v, sizeof v))
        h->chunked = true;
    if (http_get_header(eol + 1, (size_t)(end - eol - 1), "Content-Length", v, sizeof v)) {
        if (!v[0] || strlen(v) > 10) return 400;
        for (const char *c = v; *c; c++) if (*c < '0' || *c > '9') return 400;
        unsigned long long n = strtoull(v, NULL, 10);
        if (n > 0xFFFFFFFFull) return 400;
        h->has_len = true;
        h->content_len = (uint32_t)n;
    }
    /* every header line must have a name and a colon; at most one
     * Content-Length (two could be read differently by a proxy) */
    int n_len = 0;
    for (const char *l = eol + 1; l < end;) {
        const char *e = memchr(l, '\n', (size_t)(end - l));
        if (!e) break;
        const char *ee = (e > l && e[-1] == '\r') ? e - 1 : e;
        if (ee > l) {
            const char *colon = memchr(l, ':', (size_t)(ee - l));
            if (!colon || colon == l || *l == ' ' || *l == '\t') return 400;
            if (colon - l == 14 && strncasecmp(l, "Content-Length", 14) == 0 && ++n_len > 1) return 400;
        }
        l = e + 1;
    }
    return 0;
}

int http_query_param(const char *query, const char *name, char *out, size_t outmax) {
    size_t nl = strlen(name);
    for (const char *p = query; *p;) {
        const char *e = strchr(p, '&');
        if (!e) e = p + strlen(p);
        if ((size_t)(e - p) > nl && p[nl] == '=' && strncmp(p, name, nl) == 0) {
            size_t n = (size_t)(e - p - nl - 1);
            if (n >= outmax) {
                if (outmax) out[0] = 0;
                return -1;                        /* too long: refused, not truncated */
            }
            memcpy(out, p + nl + 1, n);
            out[n] = 0;
            return 1;
        }
        p = *e ? e + 1 : e;
    }
    return 0;
}
