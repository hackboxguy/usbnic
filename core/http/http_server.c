/* SPDX-License-Identifier: Apache-2.0 */
#include "usbnic/http.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lwip/pbuf.h"
#include "lwip/stats.h"
#include "lwip/tcp.h"

#include "core_api.h"
#include "http_parse.h"
#include "exp_split.h"
#include "logring.h"
#include "rx_hold.h"
#include "stats.h"

#define HTTP_MAX_CONN     5
#define HTTP_HEAD_MAX     1024     /* request line + headers */
#define HTTP_MAX_ROUTES   16
#define HTTP_POLL         2        /* tcp_poll interval: 2 x 500 ms */
#define HTTP_IDLE_POLLS   10       /* close an idle keep-alive connection after ~10 s */
#define HTTP_STALL_POLLS  20       /* close a POST body or a response that makes no
                                      progress for ~20 s (not while the app paused it) */
#define HTTP_HDR_MAX      400      /* response head; see start_response() */
#define HTTP_CHUNK        TCP_MSS
/* Response data is copied into the lwIP heap (MEM_SIZE) until acknowledged,
 * up to TCP_SND_BUF per connection. Several downloads at once would fill
 * the heap and leave nothing for DHCP, DNS, mDNS or ARP replies, so the
 * server stops queueing while less than this would remain free. */
#define HTTP_MEM_RESERVE  4096
#define HTTP_MEM_SEG_OVH  128      /* pbuf + headers per copied write */
#define HTTP_DRAIN_MAX    (64 * 1024)  /* unread body still read after an error response */

typedef enum { S_FREE, S_HEAD, S_BODY, S_HANDLER, S_SEND, S_DRAIN } conn_state_t;

typedef struct {
    const char *path;
    bool prefix;
    bool post;
    usbnic_get_fn get;
    const usbnic_post_ops_t *ops;
    uint32_t max_body;
} route_t;

struct usbnic_req {
    struct tcp_pcb *pcb;
    conn_state_t st;
    struct pbuf *rx;               /* received, not yet consumed */
    char head[HTTP_HEAD_MAX];
    size_t head_fill;
    http_head_t h;
    const route_t *route;
    uint32_t body_left;
    bool paused, keep_alive, closing;
    void *ctx;
    uint32_t peer;
    uint8_t idle;
    /* response */
    bool resp_set;
    char hdr[HTTP_HDR_MAX];
    uint16_t hdr_len, hdr_off;
    const uint8_t *body;
    uint32_t body_len, body_off;
    bool owned;
    bool mem_wait;                 /* send_more() held back for heap; on_sent of any conn retries */
    bool served;                   /* answered a request: an idle keep-alive connection now */
    usbnic_fill_fn fill;
};

usbnic_http_stats_t g_http_stats;

static usbnic_req_t conns[HTTP_MAX_CONN];
static route_t routes[HTTP_MAX_ROUTES];
static size_t n_routes;
static const usbnic_file_t *files, *core_files;    /* the app's; the core's (shell, /system) */
static size_t n_files, n_core_files;
static const http_guard_t *guard;
static uint8_t fillbuf[HTTP_CHUNK];

static err_t process(usbnic_req_t *c);

/* ---------------------------------------------------------------- helpers */

static const char *reason(int s) {
    switch (s) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 414: return "URI Too Long";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    case 505: return "HTTP Version Not Supported";
    default:  return "Status";
    }
}

static void rx_consume(usbnic_req_t *c, size_t n) {
    if (!n) return;
    c->rx = pbuf_free_header(c->rx, (u16_t)n);
    if (c->pcb) tcp_recved(c->pcb, (u16_t)n);
}

static void conn_free(usbnic_req_t *c) {
    if (c->owned && c->body) free((void *)c->body);
    if (c->rx) pbuf_free(c->rx);
    memset(c, 0, sizeof *c);
    if (g_http_stats.conns) g_http_stats.conns--;
}

static void post_abort(usbnic_req_t *c) {
    if (c->st == S_BODY && c->route && c->route->ops->end) c->route->ops->end(c, false);
}

/* returns ERR_ABRT if the pcb had to be aborted */
static err_t conn_close(usbnic_req_t *c) {
    err_t ret = ERR_OK;
    post_abort(c);
    struct tcp_pcb *pcb = c->pcb;
    if (pcb) {
        /* Ack what we hold but never read (e.g. the body of a refused POST):
         * lwIP sends RST instead of FIN when received data is unacknowledged,
         * and an RST can destroy the response still in flight. Later data
         * goes to lwIP's default handler, which acks and drops it. */
        if (c->rx) {
            tcp_recved(pcb, c->rx->tot_len);
            pbuf_free(c->rx);
            c->rx = NULL;
        }
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_sent(pcb, NULL);
        tcp_err(pcb, NULL);
        tcp_poll(pcb, NULL, 0);
        if (tcp_close(pcb) != ERR_OK) {
            tcp_abort(pcb);
            ret = ERR_ABRT;
        }
    }
    conn_free(c);
    return ret;
}

/* ---------------------------------------------------------------- send */

/* Every response: no caching, no MIME sniffing, never framed by another
 * page (clickjacking: X-Frame-Options for old browsers, CSP for new ones). */
#define SEC_HEADERS "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n" \
                    "X-Frame-Options: DENY\r\nContent-Security-Policy: frame-ancestors 'none'\r\n"
/* Pages also get a script/style policy: everything from the device itself, no
 * inline script or style. App pages may only talk to the device; /system
 * keeps connect-src open, because its CSRF self-test must send a real
 * cross-origin request to the device's other name. */
#define PAGE_CSP(conn) "Content-Security-Policy: default-src 'self'; connect-src " conn "; img-src 'self' data:; " \
                       "base-uri 'none'; form-action 'none'\r\n"
#define APP_CSP     PAGE_CSP("'self'")
#define SYSTEM_CSP  PAGE_CSP("*")
#define HEAD_500    "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n" SEC_HEADERS \
                    "Connection: close\r\n\r\n"
/* fixed text + longest reason/Allow + 10-digit length leaves >= 120 bytes for
 * the content type; the core's own types are < 40 */
_Static_assert(sizeof "HTTP/1.1 999 Request Header Fields Too Large\r\nContent-Type: \r\n"
               "Content-Length: 4294967295\r\n" SEC_HEADERS "Allow: GET, POST\r\n"
               "Connection: keep-alive\r\n\r\n" + 120 <= HTTP_HDR_MAX, "HTTP_HDR_MAX too small");
_Static_assert(sizeof "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
               "Content-Length: 4294967295\r\n" SEC_HEADERS APP_CSP
               "Connection: keep-alive\r\n\r\n" <= HTTP_HDR_MAX, "HTTP_HDR_MAX too small for a page");

/* false: the head did not fit (an app passed an absurd content type). Then
 * the response becomes a bodyless 500 and the connection closes; never a
 * truncated head. */
static bool start_response(usbnic_req_t *c, int status, const char *ctype, uint32_t len) {
    c->resp_set = true;
    c->body_len = len;
    c->body_off = 0;
    c->hdr_off = 0;
    c->st = S_SEND;
    int n = snprintf(c->hdr, sizeof c->hdr,
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\n" SEC_HEADERS
                     "%s%sConnection: %s\r\n\r\n",
                     status, reason(status), ctype, (unsigned long)len,
                     status == 405 ? "Allow: GET, POST\r\n" : "",
                     strncmp(ctype, "text/html", 9) != 0 ? ""
                     : strcmp(c->h.path, "/system") == 0 || strcmp(c->h.path, "/system.html") == 0 ? SYSTEM_CSP
                     : APP_CSP,
                     c->keep_alive ? "keep-alive" : "close");
    if (n > 0 && n < (int)sizeof c->hdr) {
        c->hdr_len = (uint16_t)n;
        return true;
    }
    LOG("http: response head too long for %s, sending 500", c->h.path);
    memcpy(c->hdr, HEAD_500, sizeof HEAD_500 - 1);
    c->hdr_len = sizeof HEAD_500 - 1;
    c->body_len = 0;
    c->keep_alive = false;
    return false;
}

#if !MEM_STATS || MEM_LIBC_MALLOC
#error "the HTTP heap reserve reads lwip_stats.mem"
#endif
/* bytes a copied write may take now without eating into the reserve */
static u16_t heap_room(void) {
    int32_t room = (int32_t)MEM_SIZE - (int32_t)lwip_stats.mem.used - HTTP_MEM_RESERVE - HTTP_MEM_SEG_OVH;
    return room <= 0 ? 0 : room > 0xFFFF ? 0xFFFF : (u16_t)room;
}

/* queue as much as lwIP takes; true when everything is queued */
static bool send_more(usbnic_req_t *c) {
    struct tcp_pcb *pcb = c->pcb;
    c->mem_wait = false;
    for (;;) {
        u16_t space = tcp_sndbuf(pcb);
        if (space == 0 || tcp_sndqueuelen(pcb) >= TCP_SND_QUEUELEN - 1) break;
        bool copy = c->hdr_off < c->hdr_len || c->fill || c->owned;
        if (copy) {
            u16_t room = heap_room();
            if (room < space) space = room;
            if (space < 256 && space < c->hdr_len - c->hdr_off + c->body_len - c->body_off) {
                if (!c->mem_wait) g_http_stats.mem_waits++;
                c->mem_wait = true;
                break;
            }
        }
        if (c->hdr_off < c->hdr_len) {
            u16_t n = (u16_t)(c->hdr_len - c->hdr_off);
            if (n > space) n = space;
            if (tcp_write(pcb, c->hdr + c->hdr_off, n, TCP_WRITE_FLAG_COPY) != ERR_OK) break;
            c->hdr_off += n;
            continue;
        }
        if (c->body_off >= c->body_len) break;
        uint32_t left = c->body_len - c->body_off;
        u16_t n = (u16_t)(left < space ? left : space);
        if (c->fill) {
            if (n > HTTP_CHUNK) n = HTTP_CHUNK;
            size_t got = c->fill(c, fillbuf, n, c->body_off);
            if (got == 0) break;                        /* producer not ready */
            if (tcp_write(pcb, fillbuf, (u16_t)got, TCP_WRITE_FLAG_COPY) != ERR_OK) break;
            c->body_off += (uint32_t)got;
        } else {
            u8_t fl = c->owned ? TCP_WRITE_FLAG_COPY : 0;     /* const: persistent */
            if (n > HTTP_CHUNK * 4) n = HTTP_CHUNK * 4;
            if (c->body_off + n < c->body_len) fl |= TCP_WRITE_FLAG_MORE;
            if (tcp_write(pcb, c->body + c->body_off, n, fl) != ERR_OK) break;
            c->body_off += n;
        }
    }
    XS_MARK(XS_WRITTEN);
    tcp_output(pcb);
    XS_MARK(XS_OUTPUT);
    return c->hdr_off >= c->hdr_len && c->body_off >= c->body_len;
}

/* response fully queued: next request or close */
static err_t response_queued(usbnic_req_t *c) {
    if (c->owned && c->body) free((void *)c->body);
    XS_MARK(XS_FREED);
    c->body = NULL;
    c->owned = false;
    c->fill = NULL;
    if (!c->keep_alive) {
        /* lwIP answers data that arrives after tcp_close() with RST, which
         * can destroy the response. Read the rest of a short body first. */
        if (c->body_left && c->body_left <= HTTP_DRAIN_MAX) {
            c->st = S_DRAIN;
            return process(c);
        }
        return conn_close(c);
    }
    c->st = S_HEAD;
    c->head_fill = 0;
    c->served = true;
    c->route = NULL;
    c->resp_set = false;
    c->ctx = NULL;
    c->paused = false;
    return process(c);                                  /* pipelined request? */
}

static err_t kick(usbnic_req_t *c) {
    if (c->st == S_SEND && send_more(c)) return response_queued(c);
    return ERR_OK;
}

static void error_resp(usbnic_req_t *c, int status, const char *why) {
    c->keep_alive = false;               /* the rest of the request is not read */
    usbnic_resp_printf(c, status, "application/json", "{\"ok\":false,\"why\":\"%s\"}", why);
}

/* ---------------------------------------------------------------- receive */

static const route_t *find_route(const char *path, bool post) {
    for (size_t i = 0; i < n_routes; i++) {
        const route_t *r = &routes[i];
        if (r->post != post) continue;
        if (r->prefix ? strncmp(path, r->path, strlen(r->path)) == 0 : strcmp(path, r->path) == 0)
            return r;
    }
    return NULL;
}

/* The core's files first: an app cannot replace the shell or /system. */
static const usbnic_file_t *find_file(const char *path) {
    if (strcmp(path, "/") == 0) path = "/index.html";
    else if (strcmp(path, "/system") == 0) path = "/system.html";
    for (size_t i = 0; i < n_core_files; i++)
        if (strcmp(core_files[i].path, path) == 0) return &core_files[i];
    for (size_t i = 0; i < n_files; i++)
        if (strcmp(files[i].path, path) == 0) return &files[i];
    return NULL;
}

static void handle_head(usbnic_req_t *c) {
    g_http_stats.reqs++;
    g_stats.http_reqs++;
    int rc = http_parse_head(c->head, c->head_fill, &c->h);
    c->keep_alive = rc == 0 && c->h.keep_alive;
    c->body_left = rc == 0 && c->h.has_len ? c->h.content_len : 0;   /* unread body */
    if (rc) {
        LOG("http: bad request (%d)", rc);
        error_resp(c, rc, "bad request");
        return;
    }
    char v[96];
    if (!usbnic_req_header(c, "Host", v, sizeof v) || !http_host_allowed(guard, v)) {
        g_http_stats.host_reject++;
        if (c->h.method == HTTP_M_POST) g_stats.csrf_reject++;    /* as before the own server */
        LOG("http: %s %s refused: Host '%s'", c->h.method == HTTP_M_POST ? "POST" : "GET",
            c->h.path, v[0] ? v : "-");
        error_resp(c, 403, "bad host");
        return;
    }
    fwupd_http_request(c->peer);           /* a trial image's "good start" */
    if (c->h.chunked) { error_resp(c, 501, "chunked body"); return; }

    if (c->h.method == HTTP_M_GET) {
        XS_MARK(XS_PARSED);
        if (c->h.has_len && c->h.content_len) { error_resp(c, 400, "body on GET"); return; }
        const route_t *r = find_route(c->h.path, false);
        if (r) {
            c->st = S_HANDLER;
            r->get(c);
            if (!c->resp_set) error_resp(c, 500, "no response");
            return;
        }
        const usbnic_file_t *f = find_file(c->h.path);
        if (f) {
            usbnic_resp_const(c, 200, f->ctype, f->data, f->len);
            return;
        }
        LOG("http: GET %s -> 404", c->h.path);
        error_resp(c, 404, "not found");
        return;
    }
    if (c->h.method != HTTP_M_POST) {
        error_resp(c, 405, "method");
        return;
    }

    const route_t *r = find_route(c->h.path, true);
    if (!r) { LOG("http: POST %s -> 404", c->h.path); error_resp(c, 404, "not found"); return; }
    /* no Content-Length (and not chunked, refused above): an empty body (RFC 9112 6.3) */
    if (!c->h.has_len) c->h.content_len = 0;
    if (c->h.content_len > r->max_body) {
        LOG("http: POST %s refused, %lu bytes", c->h.path, (unsigned long)c->h.content_len);
        error_resp(c, 413, "too large");
        return;
    }
    char why[32], origin[64] = "-";
    bool ok = http_csrf_verdict(guard, c->head, c->head_fill, why, sizeof why);
    if (ok) g_stats.csrf_ok++; else g_stats.csrf_reject++;
    usbnic_req_header(c, "Origin", origin, sizeof origin);
    LOG("http: POST %s -> %s (%s) origin=%s host=%s", c->h.path, ok ? "accepted" : "403",
        why, origin, v);
    if (!ok) { error_resp(c, 403, why); return; }
    c->route = r;
    if (r->ops->begin) {
        /* a response set inside begin() is a refusal: the body will not be
         * read, so its head must already say "Connection: close" */
        bool ka = c->keep_alive;
        c->keep_alive = false;
        int s = r->ops->begin(c, c->h.content_len);
        if (s) {
            if (!c->resp_set) error_resp(c, s, s == 503 ? "busy" : "refused");
            return;
        }
        if (c->resp_set) {                  /* response without a refusal: a bug in the app */
            LOG("http: POST %s: begin() set a response but returned 0", c->h.path);
            return;
        }
        c->keep_alive = ka;
    }
    c->st = S_BODY;
    c->body_left = c->h.content_len;
}

static err_t process(usbnic_req_t *c) {
    for (;;) {
        if (c->st == S_HEAD) {
            if (!c->rx) return ERR_OK;
            size_t n = pbuf_copy_partial(c->rx, c->head + c->head_fill,
                                         (u16_t)(HTTP_HEAD_MAX - c->head_fill), 0);
            size_t end = http_head_end(c->head, c->head_fill + n);
            if (!end) {
                if (c->head_fill + n >= HTTP_HEAD_MAX) {
                    c->head_fill = HTTP_HEAD_MAX;
                    error_resp(c, 431, "header too large");
                    return kick(c);
                }
                c->head_fill += n;
                rx_consume(c, n);
                return ERR_OK;
            }
            rx_consume(c, end - c->head_fill);
            c->head_fill = end;
            XS_MARK(XS_HEAD);
            handle_head(c);
            if (c->st == S_SEND) return kick(c);
            continue;
        }
        if (c->st == S_BODY) {
            if (c->body_left == 0) {
                c->st = S_HANDLER;
                c->route->ops->end(c, true);
                if (!c->resp_set) error_resp(c, 500, "no response");
                return kick(c);
            }
            if (c->paused || !c->rx) return ERR_OK;
            size_t take = c->rx->len < c->body_left ? c->rx->len : c->body_left;
            size_t n = c->route->ops->data ? c->route->ops->data(c, c->rx->payload, take) : take;
            if (n > take) n = take;
            rx_consume(c, n);
            c->body_left -= (uint32_t)n;
            if (n < take) { c->paused = true; return ERR_OK; }
            continue;
        }
        if (c->st == S_DRAIN) {
            while (c->rx && c->body_left) {
                size_t n = c->rx->len < c->body_left ? c->rx->len : c->body_left;
                rx_consume(c, n);
                c->body_left -= (uint32_t)n;
            }
            if (c->body_left == 0) return conn_close(c);
            return ERR_OK;
        }
        return ERR_OK;                  /* S_SEND: pipelined bytes wait in rx */
    }
}

/* ---------------------------------------------------------------- lwIP callbacks */

static err_t on_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err) {
    usbnic_req_t *c = arg;
    (void)pcb;
    if (!c) { if (p) pbuf_free(p); return ERR_OK; }
    if (!p || err != ERR_OK) {
        if (p) pbuf_free(p);
        return conn_close(c);                       /* peer closed */
    }
    c->idle = 0;
    XS_MARK(XS_RECV);
    if (!rx_hold_add(&c->rx, p)) {                 /* input held is bounded: rx_hold.h */
        g_http_stats.held_refused++;
        return ERR_MEM;                            /* lwIP keeps p and offers it again */
    }
    return process(c);
}

static err_t on_sent(void *arg, struct tcp_pcb *pcb, u16_t len) {
    (void)pcb; (void)len;
    usbnic_req_t *c = arg;
    if (!c) return ERR_OK;
    c->idle = 0;
    err_t e = kick(c);
    /* memory came free: retry connections that held back for the heap
     * reserve (their pcbs are independent of this one) */
    for (int i = 0; i < HTTP_MAX_CONN; i++)
        if (&conns[i] != c && conns[i].pcb && conns[i].mem_wait) kick(&conns[i]);
    return e;
}

static err_t on_poll(void *arg, struct tcp_pcb *pcb) {
    usbnic_req_t *c = arg;
    if (!c) { tcp_abort(pcb); return ERR_ABRT; }
    /* on_recv/on_sent reset idle: it counts polls without progress */
    if ((c->st == S_HEAD || c->st == S_DRAIN) && ++c->idle > HTTP_IDLE_POLLS) return conn_close(c);
    if (((c->st == S_BODY && !c->paused) || c->st == S_SEND) && ++c->idle > HTTP_STALL_POLLS) {
        LOG("http: %s %s stalled for %u s, closing", c->h.method == HTTP_M_POST ? "POST" : "GET",
            c->h.path, (unsigned)(HTTP_STALL_POLLS * HTTP_POLL / 2));
        g_http_stats.stalled++;
        return conn_close(c);
    }
    if (c->st == S_SEND) return kick(c);
    return ERR_OK;
}

static void on_err(void *arg, err_t err) {
    (void)err;
    usbnic_req_t *c = arg;
    if (!c) return;
    c->pcb = NULL;                                  /* already freed by lwIP */
    post_abort(c);
    conn_free(c);
}

static err_t on_accept(void *arg, struct tcp_pcb *pcb, err_t err) {
    (void)arg;
    if (err != ERR_OK || !pcb) return ERR_VAL;
    usbnic_req_t *c = NULL;
    for (int i = 0; i < HTTP_MAX_CONN; i++)
        if (conns[i].st == S_FREE) { c = &conns[i]; break; }
    if (!c) {
        /* All slots in use. A browser keeps idle keep-alive connections open
         * and opens new ones for a page load (a reload while the old page's
         * polls held the slots): close the connection that has waited longest
         * for its next request, nothing received, preferring one that already
         * answered a request. Browsers resend a request on a reused idle
         * connection the server closed. Only if none is idle: refuse (RST). */
        usbnic_req_t *v = NULL;
        for (int i = 0; i < HTTP_MAX_CONN; i++) {
            usbnic_req_t *k = &conns[i];
            if (k->st != S_HEAD || k->head_fill || k->rx) continue;
            if (!v || (k->served && !v->served) || (k->served == v->served && k->idle > v->idle)) v = k;
        }
        if (v) {
            g_http_stats.evicted++;
            conn_close(v);
            for (int i = 0; i < HTTP_MAX_CONN; i++)
                if (conns[i].st == S_FREE) { c = &conns[i]; break; }
        }
    }
    if (!c) {
        g_http_stats.refused++;
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    memset(c, 0, sizeof *c);
    c->pcb = pcb;
    c->st = S_HEAD;
    c->peer = ip_2_ip4(&pcb->remote_ip)->addr;
    g_http_stats.conns++;
    if (g_http_stats.conns > g_http_stats.conns_max) g_http_stats.conns_max = g_http_stats.conns;
    tcp_setprio(pcb, TCP_PRIO_MIN);
    tcp_arg(pcb, c);
    tcp_recv(pcb, on_recv);
    tcp_sent(pcb, on_sent);
    tcp_err(pcb, on_err);
    tcp_poll(pcb, on_poll, HTTP_POLL);
    return ERR_OK;
}

/* ---------------------------------------------------------------- API */

int usbnic_http_abort_all(const char *why) {
    int n = 0;
    for (int i = 0; i < HTTP_MAX_CONN; i++) {
        usbnic_req_t *c = &conns[i];
        if (!c->pcb) continue;
        LOG("http: %s %s aborted: %s", c->h.method == HTTP_M_POST ? "POST" : "GET",
            c->head_fill ? c->h.path : "-", why);
        post_abort(c);
        struct tcp_pcb *pcb = c->pcb;
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_sent(pcb, NULL);
        tcp_err(pcb, NULL);
        tcp_poll(pcb, NULL, 0);
        tcp_abort(pcb);
        conn_free(c);
        n++;
    }
    return n;
}

void usbnic_http_init(const http_guard_t *g, uint16_t port) {
    guard = g;
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_ANY);
    if (!pcb || tcp_bind(pcb, IP_ANY_TYPE, port) != ERR_OK) { LOG("http: bind FAILED"); return; }
    pcb = tcp_listen_with_backlog(pcb, HTTP_MAX_CONN);
    if (!pcb) { LOG("http: listen FAILED"); return; }
    tcp_accept(pcb, on_accept);
}

static route_t *add_route(const char *path, bool post) {
    if (n_routes >= HTTP_MAX_ROUTES) { LOG("http: route table full (%s)", path); return NULL; }
    route_t *r = &routes[n_routes++];
    size_t l = strlen(path);
    r->path = path;
    r->post = post;
    if (l && path[l - 1] == '*') {
        r->prefix = true;
        /* match on the part before '*': store a pointer, compare l-1 chars */
        static char prefixes[HTTP_MAX_ROUTES][32];
        snprintf(prefixes[n_routes - 1], sizeof prefixes[0], "%.*s", (int)(l - 1), path);
        r->path = prefixes[n_routes - 1];
    }
    return r;
}

void usbnic_http_get(const char *path, usbnic_get_fn fn) {
    route_t *r = add_route(path, false);
    if (r) r->get = fn;
}

void usbnic_http_post(const char *path, const usbnic_post_ops_t *ops, uint32_t max_body) {
    route_t *r = add_route(path, true);
    if (r) { r->ops = ops; r->max_body = max_body; }
}

void usbnic_http_post_resume(usbnic_req_t *r) {
    if (!r->paused) return;
    r->paused = false;
    r->idle = 0;
    process(r);
}

void usbnic_http_static(const usbnic_file_t *f, size_t n) {
    files = f;
    n_files = n;
}

void usbnic_http_core_static(const usbnic_file_t *f, size_t n) {
    core_files = f;
    n_core_files = n;
}

const char *usbnic_req_path(const usbnic_req_t *r) { return r->h.path; }
const char *usbnic_req_query(const usbnic_req_t *r) { return r->h.query; }
int usbnic_req_param(const usbnic_req_t *r, const char *name, char *out, size_t outmax) {
    return http_query_param(r->h.query, name, out, outmax);
}
bool usbnic_req_header(const usbnic_req_t *r, const char *name, char *out, size_t outmax) {
    out[0] = 0;
    const char *nl = memchr(r->head, '\n', r->head_fill);     /* skip the request line */
    if (!nl) return false;
    return http_get_header(nl + 1, r->head_fill - (size_t)(nl + 1 - r->head), name, out, outmax);
}
uint32_t usbnic_req_peer_ip(const usbnic_req_t *r) { return r->peer; }
void *usbnic_req_ctx(const usbnic_req_t *r) { return r->ctx; }
void usbnic_req_set_ctx(usbnic_req_t *r, void *ctx) { r->ctx = ctx; }

void usbnic_resp_const(usbnic_req_t *r, int status, const char *ctype, const void *body, uint32_t len) {
    r->body = start_response(r, status, ctype, len) ? body : NULL;
    r->owned = false;
}

void usbnic_resp_owned(usbnic_req_t *r, int status, const char *ctype, void *body, uint32_t len) {
    if (!start_response(r, status, ctype, len)) { free(body); body = NULL; }
    r->body = body;
    r->owned = body != NULL;
}

void usbnic_resp_printf(usbnic_req_t *r, int status, const char *ctype, const char *fmt, ...) {
    char *b = malloc(1024);
    int n = 0;
    if (b) {
        va_list ap;
        va_start(ap, fmt);
        n = vsnprintf(b, 1024, fmt, ap);
        va_end(ap);
        if (n < 0) n = 0;
        if (n > 1023) n = 1023;
    }
    usbnic_resp_owned(r, status, ctype, b, (uint32_t)n);
}

void usbnic_resp_stream(usbnic_req_t *r, int status, const char *ctype, uint32_t len, usbnic_fill_fn fill) {
    r->body = NULL;
    r->fill = start_response(r, status, ctype, len) ? fill : NULL;
}
