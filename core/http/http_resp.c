/* SPDX-License-Identifier: Apache-2.0 */
#include "http_resp.h"

#include <string.h>

const char *http_reason(int s) {
    switch (s) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 414: return "URI Too Long";
    case 426: return "Upgrade Required";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    case 505: return "HTTP Version Not Supported";
    default:  return "Status";
    }
}

typedef struct {
    char *p;
    size_t n, max;          /* max: usable bytes (the old snprintf's size - 1) */
    bool ok;
} out_t;

static void put(out_t *o, const char *s, size_t n) {
    if (!o->ok || n > o->max - o->n) { o->ok = false; return; }
    memcpy(o->p + o->n, s, n);
    o->n += n;
}

static void puts_(out_t *o, const char *s) { put(o, s, strlen(s)); }

static void put_u32(out_t *o, uint32_t v) {
    char d[10];
    int i = (int)sizeof d;
    do { d[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    put(o, d + i, sizeof d - (size_t)i);
}

static void put_int(out_t *o, int v) {
    if (v < 0) { put(o, "-", 1); put_u32(o, 0u - (uint32_t)v); }
    else put_u32(o, (uint32_t)v);
}

size_t http_resp_head(char *out, size_t max, int status, const char *ctype, uint32_t len,
                      const char *path, bool keep_alive) {
    if (max == 0) return 0;
    out_t o = {out, 0, max - 1, true};
    puts_(&o, "HTTP/1.1 ");
    put_int(&o, status);
    puts_(&o, " ");
    puts_(&o, http_reason(status));
    puts_(&o, "\r\nContent-Type: ");
    puts_(&o, ctype);
    puts_(&o, "\r\nContent-Length: ");
    put_u32(&o, len);
    puts_(&o, "\r\n" HTTP_SEC_HEADERS);
    if (status == 405) puts_(&o, "Allow: GET, POST\r\n");
    if (status == 426) puts_(&o, "Sec-WebSocket-Version: 13\r\n");   /* RFC 6455 4.4 */
    if (strncmp(ctype, "text/html", 9) == 0)
        puts_(&o, strcmp(path, "/system") == 0 || strcmp(path, "/system.html") == 0 ? HTTP_SYSTEM_CSP
                                                                                      : HTTP_APP_CSP);
    puts_(&o, keep_alive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n");
    return o.ok ? o.n : 0;
}
