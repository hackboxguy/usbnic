/* SPDX-License-Identifier: Apache-2.0 */
/* Minimal HTTP/1.1 server on the lwIP raw TCP API (plan section 5.4, option A).
 *
 * - Every request passes the Host allow-list first (GET included).
 * - POST routes also pass the token + Origin guard before any handler runs.
 * - POST bodies are streamed, never buffered: data() may consume less than
 *   it is given; the TCP window then stays closed until
 *   usbnic_http_post_resume().
 * - Responses carry Content-Length; keep-alive is supported. No CORS headers,
 *   and every response forbids framing (X-Frame-Options, CSP frame-ancestors).
 *
 * RULE: handlers never block, and the response is set synchronously.
 *   A GET handler, and a POST's end(r, true), must call exactly one
 *   usbnic_resp_*() before returning; otherwise the core answers 500. Work
 *   that takes longer than about a millisecond is an action (usbnic/app.h):
 *   its POST answers at once ("started", job id), the work runs from the
 *   app's task(), and it reports through usbnic_action_progress() / _done(),
 *   which the page polls with GET /api/job (later pushed over WebSocket).
 */
#ifndef USBNIC_HTTP_H
#define USBNIC_HTTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "http_guard.h"

typedef struct usbnic_req usbnic_req_t;

typedef void (*usbnic_get_fn)(usbnic_req_t *r);

typedef struct {
    /* after the guard passed. Return 0, or an HTTP status to refuse (no
     * further calls). To refuse with its own body, begin() sets a response
     * (usbnic_resp_*) and returns the status; otherwise the core sends
     * {"ok":false,"why":...}. */
    int    (*begin)(usbnic_req_t *r, uint32_t content_len);
    /* body bytes; return how many were consumed (0..len) */
    size_t (*data) (usbnic_req_t *r, const void *p, size_t len);
    /* complete = whole body received; must send the response if complete.
     * Not complete = connection lost, no response possible. */
    void   (*end)  (usbnic_req_t *r, bool complete);
} usbnic_post_ops_t;

typedef struct {
    const char    *path;          /* "/index.html" */
    const char    *ctype;
    const uint8_t *data;
    uint32_t       len;
} usbnic_file_t;

/* guard: Host allow-list + token for POST; kept by pointer */
void usbnic_http_init(const http_guard_t *guard, uint16_t port);
int usbnic_http_abort_all(const char *why);   /* core: every connection, now; returns how many */

/* exact path, or a prefix if the registered path ends with '*' */
void usbnic_http_get(const char *path, usbnic_get_fn fn);
void usbnic_http_post(const char *path, const usbnic_post_ops_t *ops, uint32_t max_body);
void usbnic_http_post_resume(usbnic_req_t *r);
/* the app's static files; "/" serves "/index.html". The core's own files
 * (shell, /system) are looked up first and cannot be replaced. */
void usbnic_http_static(const usbnic_file_t *files, size_t n);
/* core only: the shell and /system (core/ui, "/system" serves "/system.html") */
void usbnic_http_core_static(const usbnic_file_t *files, size_t n);

/* request */
const char *usbnic_req_path(const usbnic_req_t *r);
const char *usbnic_req_query(const usbnic_req_t *r);
/* Query parameter: 1 found; 0 absent; -1 longer than outmax - 1: out is ""
 * (a value is never truncated). Refuse the request on -1 (400). */
int         usbnic_req_param(const usbnic_req_t *r, const char *name, char *out, size_t outmax);
bool        usbnic_req_header(const usbnic_req_t *r, const char *name, char *out, size_t outmax);
uint32_t    usbnic_req_peer_ip(const usbnic_req_t *r);       /* network byte order */
void       *usbnic_req_ctx(const usbnic_req_t *r);
void        usbnic_req_set_ctx(usbnic_req_t *r, void *ctx);

/* response: exactly one per request */
/* body in persistent memory (flash, static) */
void usbnic_resp_const(usbnic_req_t *r, int status, const char *ctype, const void *body, uint32_t len);
/* body from malloc(), freed by the core when sent */
void usbnic_resp_owned(usbnic_req_t *r, int status, const char *ctype, void *body, uint32_t len);
/* small formatted body (<= 1 KB) */
void usbnic_resp_printf(usbnic_req_t *r, int status, const char *ctype, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));
/* generated body of known length; fill() writes up to max bytes at off */
typedef size_t (*usbnic_fill_fn)(usbnic_req_t *r, uint8_t *dst, size_t max, uint32_t off);
void usbnic_resp_stream(usbnic_req_t *r, int status, const char *ctype, uint32_t len, usbnic_fill_fn fill);

/* counters for /api/info */
typedef struct { uint32_t conns, conns_max, refused, evicted, reqs, host_reject, stalled, mem_waits, held_refused; } usbnic_http_stats_t;
extern usbnic_http_stats_t g_http_stats;

#endif /* USBNIC_HTTP_H */
