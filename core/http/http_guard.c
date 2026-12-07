/* SPDX-License-Identifier: Apache-2.0 */
#include "http_guard.h"

#include <stdio.h>
#include <string.h>

/* ASCII-only case fold: header names and host names are ASCII. Not newlib's
 * strncasecmp/tolower: those go through the locale tables, and on the RP2040
 * every request paid for them in flash-cache misses. */
static inline char lc(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

bool http_ci_eq(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (lc(a[i]) != lc(b[i])) return false;
    return true;
}

bool http_get_header(const char *hdrs, size_t len, const char *name, char *out, size_t outmax) {
    size_t nl = strlen(name);
    const char *p = hdrs, *end = hdrs + len;
    while (p < end) {
        const char *eol = p;
        while (eol < end && *eol != '\r' && *eol != '\n' && *eol) eol++;
        if ((size_t)(eol - p) > nl && p[nl] == ':' && http_ci_eq(p, name, nl)) {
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

/* a + b truncated to max - 1 bytes (as snprintf("%s%s") did) equals h */
static bool joined_eq(const char *h, const char *a, const char *b, size_t max) {
    size_t n = 0;
    for (const char *s = a; *s && n < max - 1; s++, n++)
        if (h[n] != *s) return false;
    for (const char *s = b; *s && n < max - 1; s++, n++)
        if (h[n] != *s) return false;
    return h[n] == 0;
}

bool http_host_allowed(const http_guard_t *g, const char *h) {
    char host[64];
    size_t n = 0;
    while (h[n] && n < sizeof host - 1) { host[n] = lc(h[n]); n++; }   /* at most 63, as before */
    host[n] = 0;
    char *colon = strchr(host, ':');
    if (colon) *colon = 0;                       /* strip :port */
    if (strcmp(host, g->ip) == 0 || strcmp(host, g->alias) == 0) return true;
    return joined_eq(host, g->hostname, ".local", 48) || joined_eq(host, g->hostname, ".usb", 48);
}

bool http_csrf_verdict(const http_guard_t *g, const char *hdrs, size_t len,
                       char *why, size_t whymax) {
    char v[96];
    if (!http_get_header(hdrs, len, g->token_header, v, sizeof v)) {
        snprintf(why, whymax, "no token");
        return false;
    }
    if (strcmp(v, g->token) != 0) {
        snprintf(why, whymax, "bad token");
        return false;
    }
    if (!http_get_header(hdrs, len, "Host", v, sizeof v) || !http_host_allowed(g, v)) {
        snprintf(why, whymax, "bad host");
        return false;
    }
    if (http_get_header(hdrs, len, "Origin", v, sizeof v)) {
        if (strncmp(v, "http://", 7) != 0 || !http_host_allowed(g, v + 7)) {
            snprintf(why, whymax, "bad origin");
            return false;
        }
    }
    snprintf(why, whymax, "ok");
    return true;
}
