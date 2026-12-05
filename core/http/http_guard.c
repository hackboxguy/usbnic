/* SPDX-License-Identifier: Apache-2.0 */
#include "http_guard.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

bool http_get_header(const char *hdrs, size_t len, const char *name, char *out, size_t outmax) {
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

bool http_host_allowed(const http_guard_t *g, const char *h) {
    char host[64], name[48];
    snprintf(host, sizeof host, "%s", h);
    char *colon = strchr(host, ':');
    if (colon) *colon = 0;                       /* strip :port */
    for (char *c = host; *c; c++) *c = (char)tolower((unsigned char)*c);
    if (strcmp(host, g->ip) == 0 || strcmp(host, g->alias) == 0) return true;
    snprintf(name, sizeof name, "%s.local", g->hostname);
    if (strcmp(host, name) == 0) return true;
    snprintf(name, sizeof name, "%s.usb", g->hostname);
    return strcmp(host, name) == 0;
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
