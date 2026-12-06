/* SPDX-License-Identifier: Apache-2.0 */
/* Raw TCP services (usbnic/tcp.h): one connection per service, the
 * leasing host only, HTTP-looking connections closed before the app sees a
 * byte, backpressure both ways. */
#include "usbnic/tcp.h"
#include "usbnic/port.h"

#include <string.h>

#include "lwip/pbuf.h"
#include "lwip/stats.h"
#include "lwip/tcp.h"
#include "lwip/priv/tcp_priv.h"   /* struct tcp_seg: unacked segments */

#include "logring.h"
#include "rx_hold.h"
#include "stats.h"
#include "tcp_guard.h"
#include "tcp_service.h"
#include "usbnic_config.h"

#define TCP_POLL           1        /* tcp_poll interval: 500 ms */
#define TCP_UNDECIDED_POLLS 4       /* still ambiguous ~2 s after its first byte: closed */
#define TCP_SILENT_POLLS   60       /* no byte at all for 30 s: closed (python-can connects,
                                       then sleeps 2 s before its first command); a silent
                                       connection also gives way to a new one */
/* as the HTTP server (http_server.c): copied writes stop while less than
 * this would remain free in the lwIP heap (DHCP, DNS, ARP need it) */
#define TCP_MEM_RESERVE    4096
#define TCP_MEM_SEG_OVH    128
/* usbnic_tcp_send() copies into this per-connection stage; it goes to lwIP
 * in one tcp_write() per main-loop pass (tcp_services_flush()), or when
 * full. Without it every send was a tcp_write() of its own, and lwIP sends
 * what it has after each received segment: one reply per segment, each a
 * buffer in the send queue until acked. */
/* While two or more sent segments are unacknowledged (a stream), the
 * stage waits until it is half full or TCP_HOLD_US old, so the stream goes
 * out in fewer, larger segments; with at most one in flight it goes at
 * once (an answer, or a frame after its "z", does not wait). Tiny segments cost the peer: Linux charges each against its
 * receive buffer at a whole buffer's size, so a few hundred one-frame
 * segments the reader has not read yet close its window (seen: python-can
 * reading a burst of 500 frames after it came, the board's ring overflowed).
 * Nagle waited for the ACK instead, up to the peer's delayed-ACK time. */
#ifndef TCP_HOLD_US
#define TCP_HOLD_US        1000
#endif
#ifndef TCP_STAGE_SIZE
#define TCP_STAGE_SIZE     256
#endif

struct usbnic_tcp_conn {
    struct svc *svc;
    struct tcp_pcb *pcb;
    struct pbuf *rx;                /* received, not yet consumed */
    bool passed;                    /* the HTTP check passed: the app knows it */
    bool delivering;
    uint8_t undecided;              /* polls since the first byte, before the check passed */
    uint8_t silent;                 /* polls without any byte */
    uint16_t staged;                /* bytes in stage, not yet given to lwIP */
    uint32_t staged_at;             /* port_time_us() of the first staged byte */
    uint8_t stage[TCP_STAGE_SIZE];
};

typedef struct svc {
    const char *name;
    uint16_t port;
    const usbnic_tcp_ops_t *ops;
    struct tcp_pcb *listen;
    struct usbnic_tcp_conn conn;
    tcp_svc_stats_t st;
} svc_t;

static svc_t svcs[USBNIC_TCP_MAX_SERVICES];
static int nsvcs;
static bool aborted;                /* the last conn_end() aborted its pcb */

/* what an lwIP callback returns after the app may have closed c */
static err_t cb_ret(const usbnic_tcp_conn_t *c) { return !c->pcb && aborted ? ERR_ABRT : ERR_OK; }

static bool stage_push(usbnic_tcp_conn_t *c);

static void conn_end(usbnic_tcp_conn_t *c, const char *why, bool abort) {
    svc_t *s = c->svc;
    struct tcp_pcb *pcb = c->pcb;
    bool told = c->passed;
    if (pcb) {
        /* what the app sent before closing; if lwIP cannot take it now
         * (send buffer full until ACKs come) it is dropped and counted:
         * waiting would need a closing state, and the closes so far
         * (malformed input, service off, peer or link gone) do not need
         * their last answer delivered */
        if (!abort && c->staged && !stage_push(c)) {
            s->st.close_unsent++;
            LOG("tcp: %s:%u closing: %u staged bytes not sent (send buffer full)",
                s->name, s->port, (unsigned)c->staged);
        }
        if (c->rx) tcp_recved(pcb, c->rx->tot_len);     /* see http_server.c conn_close() */
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_sent(pcb, NULL);
        tcp_err(pcb, NULL);
        tcp_poll(pcb, NULL, 0);
        aborted = abort || tcp_close(pcb) != ERR_OK;
        if (aborted) tcp_abort(pcb);
    } else {
        aborted = false;                            /* lwIP freed it already */
    }
    if (c->rx) pbuf_free(c->rx);
    memset(c, 0, sizeof *c);
    c->svc = s;
    LOG("tcp: %s:%u connection closed: %s", s->name, s->port, why);
    if (told && s->ops->closed) s->ops->closed(c, why);
}

/* hand held data to the app until it is full or the data is all taken */
static void deliver(usbnic_tcp_conn_t *c) {
    if (c->delivering) return;                     /* resume() from inside recv() */
    c->delivering = true;
    while (c->rx && c->pcb) {
        struct pbuf *p = c->rx;
        size_t n = c->svc->ops->recv(c, p->payload, p->len);
        if (!c->pcb) return;                       /* the app closed it in recv() */
        if (n > p->len) n = p->len;
        if (n) {
            c->svc->st.rx += n;
            c->rx = pbuf_free_header(c->rx, (u16_t)n);
            tcp_recved(c->pcb, (u16_t)n);
        }
        if (n < p->len) break;                      /* the app is full */
    }
    c->delivering = false;
}

/* the HTTP check on the first bytes; false if the connection was closed */
static bool check(usbnic_tcp_conn_t *c) {
    uint8_t b[TCP_PREFIX_MAX];
    u16_t n = c->rx ? pbuf_copy_partial(c->rx, b, sizeof b, 0) : 0;
    tcp_prefix_t v = tcp_http_prefix(b, n);
    if (v == TCP_PREFIX_MORE) return true;
    if (v == TCP_PREFIX_HTTP) {
        c->svc->st.http_rejected++;
        LOG("tcp: %s:%u: the connection starts like an HTTP request: closed, nothing passed on",
            c->svc->name, c->svc->port);
        conn_end(c, "HTTP request on a raw service", true);
        return false;
    }
    c->passed = true;
    c->svc->st.accepted++;
    LOG("tcp: %s:%u connection from the host accepted", c->svc->name, c->svc->port);
    if (c->svc->ops->accept) c->svc->ops->accept(c);
    return c->pcb != NULL;
}

static err_t on_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err) {
    usbnic_tcp_conn_t *c = arg;
    (void)pcb;
    if (!c) { if (p) pbuf_free(p); return ERR_OK; }
    if (!p || err != ERR_OK) {
        if (p) pbuf_free(p);
        conn_end(c, "closed by the peer", false);
        return cb_ret(c);
    }
    if (!c->rx && !c->passed) c->undecided = 0;   /* the 2 s start at the first byte */
    if (!rx_hold_add(&c->rx, p)) {                 /* input held is bounded: rx_hold.h */
        c->svc->st.held_refused++;
        return ERR_MEM;                            /* lwIP keeps p and offers it again */
    }
    if (!c->passed && !check(c)) return cb_ret(c);
    if (c->passed) deliver(c);
    return cb_ret(c);
}

static err_t on_sent(void *arg, struct tcp_pcb *pcb, u16_t len) {
    (void)pcb;
    usbnic_tcp_conn_t *c = arg;
    if (!c) return ERR_OK;
    c->svc->st.tx += len;
    if (c->passed && c->svc->ops->writable) c->svc->ops->writable(c);
    return cb_ret(c);
}

static err_t on_poll(void *arg, struct tcp_pcb *pcb) {
    usbnic_tcp_conn_t *c = arg;
    if (!c) { tcp_abort(pcb); return ERR_ABRT; }
    if (!c->passed && c->rx && ++c->undecided > TCP_UNDECIDED_POLLS) {
        c->svc->st.undecided++;
        conn_end(c, "no decisive first bytes within 2 s of the first", true);
        return cb_ret(c);
    }
    if (!c->passed && !c->rx && ++c->silent > TCP_SILENT_POLLS) {
        c->svc->st.silent++;
        conn_end(c, "no byte within 30 s", true);
        return cb_ret(c);
    }
    return ERR_OK;
}

static void on_err(void *arg, err_t err) {
    usbnic_tcp_conn_t *c = arg;
    if (!c) return;
    c->pcb = NULL;                                  /* already freed by lwIP */
    conn_end(c, err == ERR_RST ? "reset by the peer" : "connection error", false);
}

static err_t on_accept(void *arg, struct tcp_pcb *pcb, err_t err) {
    svc_t *s = arg;
    if (err != ERR_OK || !pcb || !s) return ERR_VAL;
    uint32_t peer = ip_2_ip4(&pcb->remote_ip)->addr;
    if (!g_stats.lease_active || peer != g_ids.ip_host) {
        s->st.refused_peer++;
        LOG("tcp: %s:%u: connection from a peer that is not the leasing host: reset", s->name, s->port);
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    if (s->conn.pcb && !s->conn.passed && !s->conn.rx) {
        /* the open one never sent a byte (a browser's preconnect, a stuck
         * client): it gives way, the new one gets the slot */
        s->st.replaced++;
        conn_end(&s->conn, "replaced by a new connection (it never sent a byte)", true);
    }
    if (s->conn.pcb) {
        s->st.refused_busy++;
        LOG("tcp: %s:%u: a second connection: reset (one at a time)", s->name, s->port);
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    usbnic_tcp_conn_t *c = &s->conn;
    memset(c, 0, sizeof *c);
    c->svc = s;
    c->pcb = pcb;
    tcp_setprio(pcb, TCP_PRIO_NORMAL);
    /* a byte stream that answers each command (slcan: "z\r" per frame):
     * with Nagle, every answer after the first waits for the host's
     * delayed ACK (~40 ms on Linux) */
    tcp_nagle_disable(pcb);
    tcp_arg(pcb, c);
    tcp_recv(pcb, on_recv);
    tcp_sent(pcb, on_sent);
    tcp_err(pcb, on_err);
    tcp_poll(pcb, on_poll, TCP_POLL);
    return ERR_OK;
}

/* ---------------------------------------------------------------- API */

int usbnic_tcp_service(const char *name, uint16_t port, const usbnic_tcp_ops_t *ops) {
    if (nsvcs >= USBNIC_TCP_MAX_SERVICES || !ops || !ops->recv) return -1;
    svc_t *s = &svcs[nsvcs];
    memset(s, 0, sizeof *s);
    s->name = name;
    s->port = port;
    s->ops = ops;
    s->conn.svc = s;
    return nsvcs++;
}

bool usbnic_tcp_enable(int svc, bool on) {
    if (svc < 0 || svc >= nsvcs) return false;
    svc_t *s = &svcs[svc];
    if (on == (s->listen != NULL)) return true;
    if (!on) {
        if (s->conn.pcb) conn_end(&s->conn, "service turned off", false);
        tcp_close(s->listen);
        s->listen = NULL;
        LOG("tcp: %s:%u off", s->name, s->port);
        return true;
    }
    ip_addr_t me;
    ip_addr_set_ip4_u32(&me, g_ids.ip_dev);        /* the USB link's address only */
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (!pcb) { LOG("tcp: %s:%u: no pcb", s->name, s->port); return false; }
    if (tcp_bind(pcb, &me, s->port) != ERR_OK) {
        LOG("tcp: %s:%u: bind failed", s->name, s->port);
        tcp_abort(pcb);
        return false;
    }
    struct tcp_pcb *l = tcp_listen_with_backlog(pcb, 1);
    if (!l) { LOG("tcp: %s:%u: listen failed", s->name, s->port); tcp_abort(pcb); return false; }
    tcp_arg(l, s);
    tcp_accept(l, on_accept);
    s->listen = l;
    s->st.enabled_count++;
    LOG("tcp: %s:%u on (the leasing host only, one connection)", s->name, s->port);
    return true;
}

bool usbnic_tcp_enabled(int svc) { return svc >= 0 && svc < nsvcs && svcs[svc].listen; }

usbnic_tcp_conn_t *usbnic_tcp_connection(int svc) {
    if (svc < 0 || svc >= nsvcs || !svcs[svc].conn.pcb || !svcs[svc].conn.passed) return NULL;
    return &svcs[svc].conn;
}

#if !MEM_STATS || MEM_LIBC_MALLOC
#error "the TCP heap reserve reads lwip_stats.mem"
#endif
/* what lwIP would take in one tcp_write() now */
static size_t lwip_space(usbnic_tcp_conn_t *c) {
    if (tcp_sndqueuelen(c->pcb) >= TCP_SND_QUEUELEN - 1) return 0;
    int32_t room = (int32_t)MEM_SIZE - (int32_t)lwip_stats.mem.used - TCP_MEM_RESERVE - TCP_MEM_SEG_OVH;
    size_t space = tcp_sndbuf(c->pcb);
    if (room <= 0) return 0;
    return (size_t)room < space ? (size_t)room : space;
}

/* the stage to lwIP; false if lwIP took none of it (it stays staged) */
static bool stage_push(usbnic_tcp_conn_t *c) {
    if (!c->staged) return true;
    if (tcp_write(c->pcb, c->stage, c->staged, TCP_WRITE_FLAG_COPY) != ERR_OK) return false;
    c->staged = 0;
    return true;
}

/* Never more than the stage has free, so usbnic_tcp_send() of up to this
 * much is a plain copy and takes all of it. A stage that is filling up
 * goes to lwIP here, before the pass ends. */
size_t usbnic_tcp_send_space(usbnic_tcp_conn_t *c) {
    if (!c || !c->pcb || !c->passed) return 0;
    if (c->staged > TCP_STAGE_SIZE / 2) stage_push(c);
    size_t space = lwip_space(c);
    space = space > c->staged ? space - c->staged : 0;
    size_t room = (size_t)(TCP_STAGE_SIZE - c->staged);
    return space < room ? space : room;
}

size_t usbnic_tcp_send(usbnic_tcp_conn_t *c, const void *data, size_t len) {
    size_t n = usbnic_tcp_send_space(c);
    if (n > len) n = len;
    if (!n) return 0;                              /* also: c is NULL or closed */
    if (!c->staged) c->staged_at = port_time_us();
    memcpy(c->stage + c->staged, data, n);
    c->staged += (uint16_t)n;
    return n;                                      /* to lwIP in tcp_services_flush() */
}

void usbnic_tcp_recv_resume(usbnic_tcp_conn_t *c) {
    if (c && c->pcb && c->passed) deliver(c);
}

void usbnic_tcp_close(usbnic_tcp_conn_t *c, const char *why) {
    if (c && c->pcb) conn_end(c, why ? why : "closed by the app", false);
}

void tcp_services_net_down(void) {
    for (int i = 0; i < nsvcs; i++)
        if (svcs[i].conn.pcb) conn_end(&svcs[i].conn, "USB link down", true);
}

int tcp_services_count(void) { return nsvcs; }

int tcp_services_abort_all(const char *why) {
    int n = 0;
    for (int i = 0; i < nsvcs; i++)
        if (svcs[i].conn.pcb) { conn_end(&svcs[i].conn, why, true); n++; }
    return n;
}

/* Once per main-loop pass, after the app's task: what the app sent in
 * this pass (the stage) goes to lwIP in one tcp_write() and out as one
 * segment. Nagle is off (an answer must not wait
 * for the peer's delayed ACK), so without this every send
 * would be a segment of its own: a received CAN frame or a 2-byte "z\r". */
void tcp_services_flush(void) {
    for (int i = 0; i < nsvcs; i++) {
        usbnic_tcp_conn_t *c = &svcs[i].conn;
        if (!c->pcb) continue;
        bool stream = c->pcb->unacked && c->pcb->unacked->next;
        if (c->staged && (!stream || c->staged >= TCP_STAGE_SIZE / 2
                          || port_time_us() - c->staged_at >= TCP_HOLD_US))
            stage_push(c);                         /* if lwIP is full: next pass */
        if (c->pcb->unsent) tcp_output(c->pcb);
    }
}

void tcp_service_info(int i, tcp_svc_info_t *out) {
    svc_t *s = &svcs[i];
    out->name = s->name;
    out->port = s->port;
    out->on = s->listen != NULL;
    out->connected = s->conn.pcb && s->conn.passed;
    out->st = s->st;
}
