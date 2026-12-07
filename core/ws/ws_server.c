/* SPDX-License-Identifier: Apache-2.0 */
/* The WebSocket stream (usbnic/ws.h): one connection, channels inside it.
 *
 * Where things happen:
 *  - lwIP callbacks only hold input (rx_hold.h), note ACK progress and end
 *    a connection the peer or lwIP ended. No app callback runs there.
 *  - ws_task() (main loop, loop_part_max index 11) parses the held input,
 *    answers control frames, runs every app callback, keeps the timers and
 *    calls tcp_output() once.
 *  - Sends copy into lwIP (TCP_WRITE_FLAG_COPY): no send buffer of our own.
 *    The bytes wait in the lwIP heap until acknowledged. The stream keeps a
 *    larger heap reserve than HTTP and the raw TCP services (WS_MEM_RESERVE
 *    against their 4 KB), so it is the first to back off. What the app may
 *    queue per main-loop pass is bounded (WS_OUT_PER_PASS).
 *  - A stream ends with a close frame, then the send side is shut
 *    (tcp_shutdown): the close frame and a FIN go out, and the page's own
 *    close frame is still received (acknowledged, dropped) instead of
 *    drawing a reset. The ending connection waits in a small list until
 *    the page closes its side or WS_CLOSE_WAIT_MS passes; the stream's slot
 *    is free at once, for a reload's new connection.
 *  - Logging: one line when a stream opens, one when it ends. Nothing on
 *    the send or receive path logs, so a subscribed log channel never
 *    feeds itself.
 */
#include "ws_server.h"

#include <stdio.h>
#include <string.h>

#include "lwip/pbuf.h"
#include "lwip/stats.h"
#include "lwip/tcp.h"

#include "logring.h"
#include "rx_hold.h"
#include "usbnic/app.h"
#include "usbnic/port.h"
#include "usbnic/ws.h"
#include "ws_frame.h"

#define WS_MEM_RESERVE    8192          /* lwIP heap the stream leaves to everyone else */
#define WS_SEG_OVH        128           /* pbuf + segment overhead per write */
#define WS_OUT_PER_PASS   (2 * TCP_MSS) /* bytes queued per main-loop pass, at most */
#define WS_PING_MS        15000         /* nothing received for this long: ping */
#define WS_DEAD_MS        30000         /* nothing received for this long: end */
#define WS_STALL_MS       20000         /* data unacknowledged without progress: end */
#define WS_CLOSE_WAIT_MS  2000          /* an ending connection waits this long for the page */
#define WS_CLOSING_MAX    2
#define WS_LOG_CHUNK      1024          /* log bytes per message */
#define WS_NAME_MAX       23

#define CH_CONTROL 0
#define CH_LOG     1

_Static_assert(USBNIC_WS_RX_MAX + 1 == WS_RX_MAX, "the parser takes a message and its tag");
_Static_assert(USBNIC_WS_MAX_CHANNELS <= 10, "tags are '0'..'9'");
_Static_assert(USBNIC_WS_MSG_MAX + 1 + 4 <= WS_OUT_PER_PASS, "a whole message fits a pass");

#if !MEM_STATS || MEM_LIBC_MALLOC
#error "the stream's heap reserve reads lwip_stats.mem"
#endif

typedef struct {
    const char *name;
    const usbnic_ws_ops_t *ops;
} chan_t;

static chan_t chans[USBNIC_WS_MAX_CHANNELS];
static int nchans;

static struct {
    struct tcp_pcb *pcb;           /* NULL: no stream */
    struct pbuf *rx;               /* received, not parsed yet */
    ws_rx_t p;
    bool msg_pending;              /* msg (inside p) waits for send room */
    ws_msg_t msg;
    uint32_t subs;                 /* bit per channel; the control channel always */
    uint32_t want_writable;        /* channels a send was refused to */
    uint32_t last_rx_ms, ping_ms, ack_ms;
    uint32_t log_pos;              /* next log byte to send */
    uint32_t budget;               /* bytes the app may still queue in this pass */
    uint32_t queued;               /* bytes queued since the last ws_task() */
} W;

static struct { struct tcp_pcb *pcb; uint32_t since_ms; } closing[WS_CLOSING_MAX];

/* unsubscribed() calls owed to the app (a stream ended inside lwIP) */
static uint32_t pend_unsub;
static const char *pend_why;

static struct {
    uint32_t opens, takeovers, refused, closes, proto_errors, dead, stalls, pings;
    uint32_t rx_msgs, rx_dropped, tx_msgs, tx_bytes, tx_refused, tx_broken;
    uint32_t log_lost, closing_aborted, queued_max;
} S;
static const char *last_close = "";

static bool sub(int ch) { return W.pcb && ch >= 0 && ch < nchans && (W.subs >> ch & 1); }

/* ---------------------------------------------------------------- the ending list */

static void closing_free(struct tcp_pcb *pcb) {
    for (int i = 0; i < WS_CLOSING_MAX; i++)
        if (closing[i].pcb == pcb) closing[i].pcb = NULL;
}

static void detach(struct tcp_pcb *pcb) {
    tcp_arg(pcb, NULL);
    tcp_recv(pcb, NULL);
    tcp_sent(pcb, NULL);
    tcp_err(pcb, NULL);
    tcp_poll(pcb, NULL, 0);
}

static err_t closing_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err) {
    (void)arg; (void)err;
    if (p) {                                   /* the page's close frame, or late data: dropped */
        tcp_recved(pcb, p->tot_len);
        pbuf_free(p);
        return ERR_OK;
    }
    closing_free(pcb);                         /* the page closed its side: done */
    detach(pcb);
    if (tcp_close(pcb) != ERR_OK) { tcp_abort(pcb); return ERR_ABRT; }
    return ERR_OK;
}

static void closing_err(void *arg, err_t err) {
    (void)err;
    closing_free((struct tcp_pcb *)arg);       /* freed by lwIP (closed, or reset) */
}

static void closing_add(struct tcp_pcb *pcb) {
    int slot = 0;
    for (int i = 0; i < WS_CLOSING_MAX; i++) {
        if (!closing[i].pcb) { slot = i; break; }
        if ((int32_t)(closing[i].since_ms - closing[slot].since_ms) < 0) slot = i;
    }
    if (closing[slot].pcb) {                   /* full: the oldest goes now */
        struct tcp_pcb *old = closing[slot].pcb;
        detach(old);
        tcp_abort(old);
        S.closing_aborted++;
    }
    closing[slot].pcb = pcb;
    closing[slot].since_ms = port_time_ms();
    tcp_arg(pcb, pcb);
    tcp_recv(pcb, closing_recv);
    tcp_err(pcb, closing_err);
}

/* ---------------------------------------------------------------- sending */

/* what one message may take now: send buffer, queue length, the heap
 * reserve and (for the app) this pass's budget */
static size_t room(bool budget) {
    if (!W.pcb) return 0;
    if (tcp_sndqueuelen(W.pcb) + 6 > TCP_SND_QUEUELEN) return 0;
    int32_t heap = (int32_t)MEM_SIZE - (int32_t)lwip_stats.mem.used - WS_MEM_RESERVE - 2 * WS_SEG_OVH;
    if (heap <= 0) return 0;
    size_t r = tcp_sndbuf(W.pcb);
    if ((size_t)heap < r) r = (size_t)heap;
    if (budget && W.budget < r) r = W.budget;
    return r;
}

static bool end_stream(uint16_t code, const char *why);

/* one frame: header [+ tag] + data, whole or not at all */
static bool frame_out(uint8_t op, int tag, const void *data, size_t len, bool budget) {
    uint8_t h[WS_HEAD_MAX + 1];
    size_t hl = ws_frame_head(h, op, len + (tag >= 0));
    if (tag >= 0) h[hl++] = (uint8_t)('0' + tag);
    size_t need = hl + len;
    if (room(budget) < need) return false;
    /* room() made sure lwIP can take both writes; if it still refuses one
     * after the first went in, the stream is broken: end it */
    if (tcp_write(W.pcb, h, (u16_t)hl, TCP_WRITE_FLAG_COPY | (len ? TCP_WRITE_FLAG_MORE : 0)) != ERR_OK) return false;
    if (len && tcp_write(W.pcb, data, (u16_t)len, TCP_WRITE_FLAG_COPY) != ERR_OK) {
        S.tx_broken++;
        end_stream(0, "send failed inside a frame");
        return false;
    }
    if (budget) W.budget = W.budget > need ? W.budget - (uint32_t)need : 0;
    W.queued += (uint32_t)need;
    return true;
}

static bool control_out(const char *s) {
    return frame_out(WS_OP_TEXT, CH_CONTROL, s, strlen(s), false);
}

/* ---------------------------------------------------------------- ending a stream */

/* End the open stream: a close frame with code (0: none, the TCP side is
 * already gone or broken), then the send side shut; the connection waits
 * in the ending list. App callbacks are owed (pend_unsub), not called:
 * this may run inside lwIP. true: the connection had to be aborted (a
 * caller inside its lwIP callback then returns ERR_ABRT). */
static bool end_stream(uint16_t code, const char *why) {
    struct tcp_pcb *pcb = W.pcb;
    bool aborted = false;
    if (!pcb) return false;
    if (code) {
        uint8_t c[2] = {(uint8_t)(code >> 8), (uint8_t)code};
        frame_out(WS_OP_CLOSE, -1, c, 2, false);          /* best effort */
    }
    if (W.rx) {                                           /* acknowledge what we hold */
        tcp_recved(pcb, W.rx->tot_len);
        pbuf_free(W.rx);
    }
    pend_unsub |= W.subs & ~1u;
    pend_why = why;
    memset(&W, 0, sizeof W);
    detach(pcb);
    if (tcp_shutdown(pcb, 0, 1) != ERR_OK) {
        tcp_abort(pcb);
        aborted = true;
    } else {
        tcp_output(pcb);
        closing_add(pcb);
    }
    S.closes++;
    last_close = why;
    LOG("ws: stream closed: %s", why);
    return aborted;
}

/* the same, at once, with a reset: link down, rescue, reboot */
static int abort_stream(const char *why) {
    int n = 0;
    for (int i = 0; i < WS_CLOSING_MAX; i++) {
        if (!closing[i].pcb) continue;
        detach(closing[i].pcb);
        tcp_abort(closing[i].pcb);
        closing[i].pcb = NULL;
        n++;
    }
    struct tcp_pcb *pcb = W.pcb;
    if (!pcb) return n;
    if (W.rx) pbuf_free(W.rx);
    pend_unsub |= W.subs & ~1u;
    pend_why = why;
    memset(&W, 0, sizeof W);
    detach(pcb);
    tcp_abort(pcb);
    S.closes++;
    last_close = why;
    LOG("ws: stream closed: %s", why);
    return n + 1;
}

/* ---------------------------------------------------------------- lwIP callbacks of the open stream */

static err_t on_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err) {
    (void)arg; (void)pcb;
    if (!p || err != ERR_OK) {
        if (p) pbuf_free(p);
        return end_stream(0, "the page closed the connection") ? ERR_ABRT : ERR_OK;
    }
    if (!rx_hold_add(&W.rx, p)) return ERR_MEM;           /* lwIP offers it again */
    W.last_rx_ms = port_time_ms();
    W.ping_ms = 0;
    return ERR_OK;
}

static err_t on_sent(void *arg, struct tcp_pcb *pcb, u16_t len) {
    (void)arg; (void)pcb; (void)len;
    W.ack_ms = port_time_ms();
    return ERR_OK;
}

static void on_err(void *arg, err_t err) {
    (void)arg; (void)err;
    if (!W.pcb) return;
    W.pcb = NULL;                                         /* freed by lwIP */
    if (W.rx) pbuf_free(W.rx);
    pend_unsub |= W.subs & ~1u;
    pend_why = "connection reset";
    memset(&W, 0, sizeof W);
    S.closes++;
    last_close = "connection reset";
    LOG("ws: stream closed: connection reset");
}

/* ---------------------------------------------------------------- the core's side */

void ws_refused(void) { S.refused++; }

void ws_adopt(struct tcp_pcb *pcb, struct pbuf *rx) {
    /* Takeover. The caller has checked the WHOLE handshake (Host, upgrade,
     * version, key, Origin and the per-boot token): only a page that could
     * open a stream of its own may end the one that is open. A request that
     * fails any check never gets here and leaves the open stream alone. */
    bool took = W.pcb != NULL;
    if (took) {
        S.takeovers++;
        end_stream(WS_CLOSE_TAKEN_OVER, "taken over by a newer page");
    }
    memset(&W, 0, sizeof W);
    W.pcb = pcb;
    W.rx = rx;
    ws_rx_init(&W.p);
    W.subs = 1u << CH_CONTROL;
    W.last_rx_ms = W.ack_ms = port_time_ms();
    W.budget = WS_OUT_PER_PASS;
    tcp_arg(pcb, NULL);
    tcp_recv(pcb, on_recv);
    tcp_sent(pcb, on_sent);
    tcp_err(pcb, on_err);
    tcp_poll(pcb, NULL, 0);
    S.opens++;
    LOG("ws: stream open%s", took ? " (took over from the older page)" : "");
    char hello[48 + USBNIC_WS_MAX_CHANNELS * (WS_NAME_MAX + 3)];
    int n = snprintf(hello, sizeof hello, "{\"hello\":1,\"api\":%d,\"channels\":[", USBNIC_API_VERSION);
    for (int i = 1; i < nchans; i++)
        n += snprintf(hello + n, sizeof hello - (size_t)n, "%s\"%s\"", i > 1 ? "," : "", chans[i].name);
    snprintf(hello + n, sizeof hello - (size_t)n, "]}");
    control_out(hello);
}

void ws_net_down(void) { abort_stream("USB link down"); }

int ws_abort_all(const char *why) { return abort_stream(why); }

/* ---------------------------------------------------------------- input */

static int chan_by_name(const char *s, size_t n) {
    for (int i = 1; i < nchans; i++)
        if (strlen(chans[i].name) == n && memcmp(chans[i].name, s, n) == 0) return i;
    return -1;
}

/* '{"sub":"name"}' or '{"unsub":"name"}'. false: no room for the answer
 * yet (try again next pass). */
static bool control_in(const char *s, size_t n) {
    bool on;
    size_t k;
    if (n > 8 && memcmp(s, "{\"sub\":\"", 8) == 0) { on = true; k = 8; }
    else if (n > 10 && memcmp(s, "{\"unsub\":\"", 10) == 0) { on = false; k = 10; }
    else { end_stream(1003, "unknown command from the page"); return true; }
    if (n < k + 2 || memcmp(s + n - 2, "\"}", 2) != 0) { end_stream(1003, "unknown command from the page"); return true; }
    const char *name = s + k;
    size_t nl = n - k - 2;
    if (nl > WS_NAME_MAX || memchr(name, '"', nl) || memchr(name, '\\', nl)) {
        end_stream(1003, "unknown command from the page");
        return true;
    }
    if (room(false) < 96) return false;
    int ch = chan_by_name(name, nl);
    char ans[96];
    snprintf(ans, sizeof ans, "{\"%s\":\"%.*s\",\"ok\":%s}", on ? "sub" : "unsub", (int)nl, name,
             ch < 0 ? "false,\"why\":\"unknown channel\"" : "true");
    control_out(ans);
    if (ch < 0) return true;
    const usbnic_ws_ops_t *ops = chans[ch].ops;
    bool was = W.subs >> ch & 1;
    if (on && !was) {
        W.subs |= 1u << ch;
        if (ch == CH_LOG) W.log_pos = logring_total() - (uint32_t)logring_used();   /* the ring first */
        if (ops && ops->subscribed) ops->subscribed(ch);
    } else if (!on && was) {
        W.subs &= ~(1u << ch);
        W.want_writable &= ~(1u << ch);
        if (ops && ops->unsubscribed) ops->unsubscribed(ch, "unsubscribed");
    }
    return true;
}

/* false: needs send room it does not have yet */
static bool handle(const ws_msg_t *m) {
    switch (m->op) {
    case WS_OP_PING:
        return frame_out(WS_OP_PONG, -1, m->data, m->len, false);
    case WS_OP_PONG:
        return true;                                      /* receiving it was the point */
    case WS_OP_CLOSE:
        end_stream(m->close_code == WS_CLOSE_NO_STATUS ? WS_CLOSE_NORMAL : m->close_code,
                   "closed by the page");
        return true;
    default:
        break;
    }
    S.rx_msgs++;
    bool text = m->op == WS_OP_TEXT;
    int ch = m->len ? m->data[0] - '0' : -1;
    if (ch < 0 || ch >= nchans) { end_stream(1003, "message without a known channel"); return true; }
    if (ch == CH_CONTROL) {
        if (!text) { end_stream(1003, "binary message on the control channel"); return true; }
        return control_in((const char *)m->data + 1, m->len - 1);
    }
    const usbnic_ws_ops_t *ops = chans[ch].ops;
    if (!(W.subs >> ch & 1) || !ops || !ops->message) { S.rx_dropped++; return true; }
    ops->message(ch, text, m->data + 1, m->len - 1);
    return true;
}

static void input(void) {
    while (W.pcb) {
        if (W.msg_pending) {
            ws_msg_t m = W.msg;
            if (!handle(&m)) return;                      /* no room: next pass */
            W.msg_pending = false;
            continue;
        }
        struct pbuf *q = W.rx;
        if (!q) return;
        if (!q->len) {                                    /* an empty buffer in the chain */
            W.rx = q->next;
            if (W.rx) pbuf_ref(W.rx);
            pbuf_free(q);
            continue;
        }
        size_t used = 0;
        ws_msg_t m;
        uint16_t code = 0;
        ws_rx_result_t r = ws_rx_feed(&W.p, q->payload, q->len, &used, &m, &code);
        if (used) {
            W.rx = pbuf_free_header(W.rx, (u16_t)used);
            tcp_recved(W.pcb, (u16_t)used);
        }
        if (r == WS_RX_ERR) {
            S.proto_errors++;
            end_stream(code, code == WS_CLOSE_BAD_DATA ? "protocol error (text not ASCII)"
                           : code == WS_CLOSE_TOO_BIG ? "protocol error (message too big or fragmented)"
                           : "protocol error");
            return;
        }
        if (r == WS_RX_MSG) {
            W.msg = m;
            W.msg_pending = true;
        }
    }
}

/* ---------------------------------------------------------------- the step */

static void log_pump(void) {
    if (!(W.subs >> CH_LOG & 1)) return;
    uint32_t total = logring_total();
    while (W.pcb && W.log_pos != total) {
        size_t n;
        const char *sp = logring_span(W.log_pos, &n);
        if (!sp) {                                         /* overwritten before it was sent */
            uint32_t oldest = total - (uint32_t)logring_used(), lost = oldest - W.log_pos;
            char note[64];
            int k = snprintf(note, sizeof note, "\n[log: %lu bytes overwritten before they were sent]\n",
                             (unsigned long)lost);
            if (!frame_out(WS_OP_BIN, CH_LOG, note, (size_t)k, true)) return;
            S.log_lost += lost;
            W.log_pos = oldest;
            continue;
        }
        size_t r = room(true);
        if (r <= 5) return;
        if (n > WS_LOG_CHUNK) n = WS_LOG_CHUNK;
        if (n > r - 5) n = r - 5;
        if (!frame_out(WS_OP_BIN, CH_LOG, sp, n, true)) return;
        S.tx_msgs++;
        S.tx_bytes += (uint32_t)n;
        W.log_pos += (uint32_t)n;
    }
}

void ws_task(void) {
    uint32_t now = port_time_ms();
    if (pend_unsub) {                                      /* owed from an ending stream */
        uint32_t m = pend_unsub;
        const char *why = pend_why;
        pend_unsub = 0;
        for (int ch = 1; ch < nchans; ch++)
            if ((m >> ch & 1) && chans[ch].ops && chans[ch].ops->unsubscribed)
                chans[ch].ops->unsubscribed(ch, why);
    }
    for (int i = 0; i < WS_CLOSING_MAX; i++) {
        if (closing[i].pcb && now - closing[i].since_ms >= WS_CLOSE_WAIT_MS) {
            struct tcp_pcb *pcb = closing[i].pcb;
            closing[i].pcb = NULL;
            detach(pcb);
            tcp_abort(pcb);                                /* the page did not close its side */
            S.closing_aborted++;
        }
    }
    if (W.queued > S.queued_max) S.queued_max = W.queued;
    W.queued = 0;
    if (!W.pcb) return;

    input();
    if (!W.pcb) return;

    if (now - W.last_rx_ms >= WS_DEAD_MS) {
        S.dead++;
        end_stream(WS_CLOSE_GOING_AWAY, "no answer from the page for 30 s");
        return;
    }
    if (now - W.last_rx_ms >= WS_PING_MS && !W.ping_ms && frame_out(WS_OP_PING, -1, NULL, 0, false)) {
        W.ping_ms = now | 1;
        S.pings++;
    }
    if (!W.pcb->unacked) W.ack_ms = now;                  /* the stall clock runs only while data waits */
    else if (now - W.ack_ms >= WS_STALL_MS) {
        S.stalls++;
        end_stream(WS_CLOSE_GOING_AWAY, "stalled: nothing acknowledged for 20 s");
        return;
    }

    log_pump();
    if (W.pcb && W.want_writable && room(false) >= 2 * TCP_MSS) {
        uint32_t w = W.want_writable;
        W.want_writable = 0;
        for (int ch = 1; ch < nchans && W.pcb; ch++)
            if ((w >> ch & 1) && (W.subs >> ch & 1) && chans[ch].ops && chans[ch].ops->writable)
                chans[ch].ops->writable(ch);
    }
    if (W.pcb && W.pcb->unsent) tcp_output(W.pcb);
    if (W.pcb) W.budget = WS_OUT_PER_PASS;                 /* for the next pass's app task */
}

/* ---------------------------------------------------------------- the apps' side */

int usbnic_ws_channel(const char *name, const usbnic_ws_ops_t *ops) {
    size_t n = strlen(name);
    if (nchans >= USBNIC_WS_MAX_CHANNELS || !n || n > WS_NAME_MAX || chan_by_name(name, n) >= 0) {
        LOG("ws: channel '%s' not registered", name);
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) {
            LOG("ws: channel '%s' not registered (name)", name);
            return -1;
        }
    }
    chans[nchans] = (chan_t){name, ops};
    return nchans++;
}

bool usbnic_ws_subscribed(int ch) { return ch > CH_LOG && sub(ch); }

size_t usbnic_ws_space(int ch) {
    if (!usbnic_ws_subscribed(ch)) return 0;
    size_t r = room(true);
    if (r <= 5) return 0;                                  /* header (up to 4 here) and tag */
    r -= 5;
    return r < USBNIC_WS_MSG_MAX ? r : USBNIC_WS_MSG_MAX;
}

static size_t send_op(int ch, uint8_t op, const void *data, size_t len) {
    if (!usbnic_ws_subscribed(ch) || len > USBNIC_WS_MSG_MAX) return 0;
    if (!frame_out(op, ch, data, len, true)) {
        if (W.pcb) W.want_writable |= 1u << ch;
        S.tx_refused++;
        return 0;
    }
    S.tx_msgs++;
    S.tx_bytes += (uint32_t)len;
    return len;
}

size_t usbnic_ws_send(int ch, const void *data, size_t len) { return send_op(ch, WS_OP_BIN, data, len); }
size_t usbnic_ws_send_text(int ch, const char *s, size_t len) { return send_op(ch, WS_OP_TEXT, s, len); }

/* ---------------------------------------------------------------- init, /api/info */

void ws_init(void) {
    nchans = 0;
    chans[nchans++] = (chan_t){"control", NULL};          /* '0' */
    chans[nchans++] = (chan_t){"log", NULL};              /* '1': fed by ws_task */
}

void ws_info(json_t *j) {
    json_obj(j, "ws");
    json_bool(j, "connected", W.pcb != NULL);
    json_arr(j, "subs");
    for (int i = 1; i < nchans; i++)
        if (sub(i)) json_str(j, NULL, chans[i].name);
    json_arr_end(j);
    json_u32(j, "opens", S.opens);
    json_u32(j, "takeovers", S.takeovers);
    json_u32(j, "refused", S.refused);
    json_u32(j, "closes", S.closes);
    json_str(j, "last_close", last_close);
    json_u32(j, "proto_errors", S.proto_errors);
    json_u32(j, "dead", S.dead);
    json_u32(j, "stalls", S.stalls);
    json_u32(j, "pings", S.pings);
    json_u32(j, "rx_msgs", S.rx_msgs);
    json_u32(j, "rx_dropped", S.rx_dropped);
    json_u32(j, "tx_msgs", S.tx_msgs);
    json_u32(j, "tx_bytes", S.tx_bytes);
    json_u32(j, "tx_refused", S.tx_refused);
    json_u32(j, "tx_broken", S.tx_broken);
    json_u32(j, "log_lost", S.log_lost);
    json_u32(j, "closing_aborted", S.closing_aborted);
    json_u32(j, "queued_max", S.queued_max);               /* bytes queued in one pass, peak */
    json_obj_end(j);
}

void ws_reset_max(void) { S.queued_max = 0; }
