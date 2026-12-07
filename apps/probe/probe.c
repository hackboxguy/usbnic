/* SPDX-License-Identifier: Apache-2.0 */
/* probe: USB-NIC diagnostics app (reference + regression test).
 *
 * The core serves the page shell, /api/session, /api/info, /api/log,
 * /api/bbN.txt, /api/csrf-check, /api/bootsel and the action API. probe adds:
 *
 *   GET  /, /app.js         page (static, embedded; /usbnic.js, /usbnic.css: core/ui shell)
 *   GET  /api/source?kb=N   N KB generated pattern, max 4096 (download test)
 *   POST /api/sink?work=US  discard body; US us of simulated work per KB via the
 *                           TCP window (default 2000, max 16 MB body) (upload test)
 *   action probe.consume    read an upload through the data source: CRC32,
 *                           optional simulated work (work=US per KB)
 *   action probe.wait       run for ms=N milliseconds with progress (job API test)
 *   WS channel probe.stream throughput over the WebSocket stream: the page
 *                           sends {"kb":N} (1..65536), the device sends N
 *                           binary messages of 1024 bytes (u32 sequence
 *                           number, then 255 words mix32(seq << 8 | i), little
 *                           endian), then {"done":N,"ms":T,"waits":W} as text
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lwip/timeouts.h"
#include "usbnic/port.h"

#include "logring.h"
#include "stats.h"
#include "usbnic/app.h"
#include "usbnic/tcp.h"

#define SOURCE_MAX_KB   4096
#define SINK_MAX_BYTES  (16u * 1024 * 1024)

static struct { uint32_t source_runs, sink_runs, sink_aborts, consume_runs, wait_runs; } P;

/* ---- /api/source: deterministic pattern, byte o = lowbias32(o/4) >> 8*(o%4) ---- */

static inline uint32_t mix32(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static size_t fill_source(usbnic_req_t *r, uint8_t *buffer, size_t count, uint32_t o) {
    (void)r;
    size_t i = 0;
    while (i < count && (o & 3)) { buffer[i++] = (uint8_t)(mix32(o >> 2) >> (8 * (o & 3))); o++; }
    for (; i + 4 <= count; i += 4, o += 4) {          /* one hash per word */
        uint32_t v = mix32(o >> 2);
        buffer[i] = (uint8_t)v; buffer[i + 1] = (uint8_t)(v >> 8);
        buffer[i + 2] = (uint8_t)(v >> 16); buffer[i + 3] = (uint8_t)(v >> 24);
    }
    for (; i < count; i++, o++) buffer[i] = (uint8_t)(mix32(o >> 2) >> (8 * (o & 3)));
    g_stats.last_http_ms = port_time_ms();
    return count;
}

static void get_source(usbnic_req_t *r) {
    char v[12];
    uint32_t kb = 1024;
    int pr = usbnic_req_param(r, "kb", v, sizeof v);
    if (pr < 0) {
        usbnic_resp_printf(r, 400, "application/json", "{\"ok\":false,\"why\":\"kb too long\"}");
        return;
    }
    if (pr) kb = (uint32_t)strtoul(v, NULL, 10);
    if (kb == 0) kb = 1;
    if (kb > SOURCE_MAX_KB) kb = SOURCE_MAX_KB;
    P.source_runs++;
    LOG("http: GET /api/source %lu KB", (unsigned long)kb);
    usbnic_resp_stream(r, 200, "application/octet-stream", kb * 1024, fill_source);
}

/* ---- POST /api/sink: the "work" is the TCP window, not the data ---- */

static struct {
    usbnic_req_t *conn;
    uint32_t content_len, bytes, work_us_per_kb;
    uint64_t t_start_us;
    bool timer_on;
} sink;

static struct { uint32_t bytes, ms, kBps, work; } sink_last;

/* Simulated work of work_us_per_kb per KB: bytes that may be taken now,
 * from the total since the start (a per-read credit rounded each small read
 * down and ran ~12 % fast on RP2350, where reads are a few bytes each). */
static uint64_t paced_allowance(uint64_t t_start_us, uint32_t work_us_per_kb, uint32_t done) {
    uint64_t total = (port_time_us64() - t_start_us) * 1024u / work_us_per_kb;
    return total > done ? total - done : 0;
}

static void sink_timer(void *arg) {
    (void)arg;
    sink.timer_on = false;
    if (sink.conn) usbnic_http_post_resume(sink.conn);
}

static int sink_begin(usbnic_req_t *r, uint32_t len) {
    if (sink.conn) { LOG("http: POST /api/sink refused, another upload is running"); return 503; }
    char v[12];
    memset(&sink, 0, sizeof sink);
    sink.work_us_per_kb = 2000;
    int pr = usbnic_req_param(r, "work", v, sizeof v);
    if (pr < 0) { sink.conn = NULL; return 400; }
    if (pr) sink.work_us_per_kb = (uint32_t)strtoul(v, NULL, 10);
    if (sink.work_us_per_kb > 100000) sink.work_us_per_kb = 100000;
    sink.conn = r;
    sink.content_len = len;
    sink.t_start_us = port_time_us64();
    P.sink_runs++;
    LOG("http: POST /api/sink %lu bytes, work %lu us/KB", (unsigned long)len,
        (unsigned long)sink.work_us_per_kb);
    return 0;
}

/* simulated work: accept 1 KB per work_us_per_kb; the core keeps the TCP
 * window closed for the rest until the timer resumes the request */
static size_t sink_data(usbnic_req_t *r, const void *p, size_t len) {
    (void)r; (void)p;
    g_stats.last_http_ms = port_time_ms();
    size_t n = len;
    if (sink.work_us_per_kb) {
        uint64_t allowed = paced_allowance(sink.t_start_us, sink.work_us_per_kb, sink.bytes);
        if (allowed < n) n = (size_t)allowed;
        if (n < len && !sink.timer_on) {
            sink.timer_on = true;
            sys_timeout(1, sink_timer, NULL);
        }
    }
    sink.bytes += (uint32_t)n;
    return n;
}

static void sink_end(usbnic_req_t *r, bool complete) {
    uint32_t ms = (uint32_t)((port_time_us64() - sink.t_start_us) / 1000);
    if (sink.timer_on) { sys_untimeout(sink_timer, NULL); sink.timer_on = false; }
    sink.conn = NULL;
    if (!complete) {
        P.sink_aborts++;
        LOG("http: sink ABORTED after %lu of %lu bytes", (unsigned long)sink.bytes,
            (unsigned long)sink.content_len);
        return;
    }
    sink_last.bytes = sink.bytes;
    sink_last.ms = ms ? ms : 1;
    sink_last.kBps = (uint32_t)((uint64_t)sink.bytes * 1000 / 1024 / sink_last.ms);
    sink_last.work = sink.work_us_per_kb;
    LOG("http: sink done %lu bytes in %lu ms = %lu KB/s", (unsigned long)sink.bytes,
        (unsigned long)ms, (unsigned long)sink_last.kBps);
    usbnic_resp_printf(r, 200, "application/json",
                       "{\"bytes\":%lu,\"ms\":%lu,\"kBps\":%lu,\"work_us_per_kb\":%lu}",
                       (unsigned long)sink_last.bytes, (unsigned long)sink_last.ms,
                       (unsigned long)sink_last.kBps, (unsigned long)sink_last.work);
}

static const usbnic_post_ops_t sink_ops = {sink_begin, sink_data, sink_end};

/* ---- action probe.consume: an upload through the data source ---- */

static uint32_t crc32_nibble(uint32_t crc, const uint8_t *p, size_t n) {
    static const uint32_t t[16] = {
        0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
        0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C};
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ t[crc & 15];
        crc = (crc >> 4) ^ t[crc & 15];
    }
    return ~crc;
}

static struct {
    const usbnic_job_t *job;
    uint32_t crc, bytes, work_us_per_kb;
    uint64_t t_start_us;
} C;

static int consume_start(const usbnic_job_t *job) {
    char v[12];
    memset(&C, 0, sizeof C);
    int pr = usbnic_job_param(job, "work", v, sizeof v);
    if (pr < 0) return 400;
    if (pr) C.work_us_per_kb = (uint32_t)strtoul(v, NULL, 10);
    if (C.work_us_per_kb > 100000) return 400;
    C.job = job;
    C.t_start_us = port_time_us64();
    P.consume_runs++;
    usbnic_action_progress(0, "receiving");
    return 0;
}

static void consume_task(void) {
    if (!C.job) return;
    usbnic_source_t *s = C.job->src;
    uint8_t buf[512];
    for (int i = 0; i < 8; i++) {             /* <= 4 KB per pass, then let the loop run */
        size_t max = sizeof buf;
        if (C.work_us_per_kb) {               /* simulated work: 1 KB per work_us_per_kb */
            uint64_t allowed = paced_allowance(C.t_start_us, C.work_us_per_kb, C.bytes);
            if (allowed < max) max = (size_t)allowed;
        }
        size_t n = max ? usbnic_source_read(s, buf, max) : 0;
        if (!n) break;
        C.crc = crc32_nibble(C.crc, buf, n);
        C.bytes += (uint32_t)n;
    }
    uint32_t size = usbnic_source_size(s);
    if (size) usbnic_action_progress((uint8_t)((uint64_t)C.bytes * 100 / size), "receiving");
    switch (usbnic_source_state(s)) {
    case USBNIC_SRC_MORE:
        return;
    case USBNIC_SRC_FAILED:                   /* the core ends the job as failed */
        C.job = NULL;
        return;
    case USBNIC_SRC_END: {
        uint32_t ms = (uint32_t)((port_time_us64() - C.t_start_us) / 1000);
        char msg[80];
        snprintf(msg, sizeof msg, "%lu bytes crc32 %08lx in %lu ms = %lu KB/s", (unsigned long)C.bytes,
                 (unsigned long)C.crc, (unsigned long)ms,
                 (unsigned long)((uint64_t)C.bytes * 1000 / 1024 / (ms ? ms : 1)));
        C.job = NULL;
        usbnic_action_done(true, msg);
        return;
    }
    }
}

static void consume_cancel(void) { C.job = NULL; }

static const usbnic_action_t act_consume = {
    .id = "probe.consume", .title = "Upload test through the data source",
    .flags = USBNIC_ACT_NEEDS_SOURCE, .start = consume_start, .cancel = consume_cancel,
};

/* ---- action probe.wait: a long job without data ---- */

static struct { bool on; uint32_t ms; uint64_t t0; } W;

static int wait_start(const usbnic_job_t *job) {
    char v[12];
    if (usbnic_job_param(job, "ms", v, sizeof v) <= 0) return 400;
    uint32_t ms = (uint32_t)strtoul(v, NULL, 10);
    if (ms > 600000) return 400;
    W.on = true;
    W.ms = ms;
    W.t0 = port_time_us64();
    P.wait_runs++;
    if (ms == 0) { W.on = false; usbnic_action_done(true, "waited 0 ms"); }
    return 0;
}

static void wait_task(void) {
    if (!W.on) return;
    uint32_t el = (uint32_t)((port_time_us64() - W.t0) / 1000);
    if (el < W.ms) { usbnic_action_progress((uint8_t)((uint64_t)el * 100 / W.ms), "waiting"); return; }
    W.on = false;
    char msg[40];
    snprintf(msg, sizeof msg, "waited %lu ms", (unsigned long)W.ms);
    usbnic_action_done(true, msg);
}

static void wait_cancel(void) { W.on = false; }

static const usbnic_action_t act_wait = {
    .id = "probe.wait", .title = "Wait (job API test)",
    .start = wait_start, .cancel = wait_cancel,
};

/* ---- raw TCP echo service (port 7): the test service for usbnic/tcp.h ----
 * Echoes what it receives, taking only what it can send back at once: a
 * client that writes without reading fills the send buffer, the service
 * stops taking data and the TCP window closes (backpressure both ways).
 * Off after every boot; the action probe.echo turns it on or off. */

#define ECHO_PORT 7
static int echo_svc = -1;
static struct { uint32_t conns, bytes; } E;

static void echo_accept(usbnic_tcp_conn_t *c) { (void)c; E.conns++; }

static size_t echo_recv(usbnic_tcp_conn_t *c, const void *p, size_t len) {
    size_t n = usbnic_tcp_send(c, p, len);
    E.bytes += n;
    return n;
}

static void echo_writable(usbnic_tcp_conn_t *c) { usbnic_tcp_recv_resume(c); }

static const usbnic_tcp_ops_t echo_ops = {
    .accept = echo_accept, .recv = echo_recv, .writable = echo_writable,
};

static int echo_start(const usbnic_job_t *job) {
    char v[4];
    if (usbnic_job_param(job, "on", v, sizeof v) <= 0 || (strcmp(v, "0") && strcmp(v, "1"))) {
        usbnic_action_why("on=1 or on=0");
        return 400;
    }
    bool on = v[0] == '1';
    if (!usbnic_tcp_enable(echo_svc, on)) {
        usbnic_action_why("could not listen");
        return 500;
    }
    usbnic_action_done(true, on ? "echo service on (TCP port 7)" : "echo service off");
    return 0;
}

static const usbnic_action_t act_echo = {
    .id = "probe.echo", .title = "Raw TCP echo service on port 7 (on=1/0)",
    .start = echo_start,
};

/* ---- probe.stream (WebSocket): as fast as the stream takes it ---- */

#define STREAM_MAX_KB 65536

static int st_ch = -1;
static struct {
    uint32_t left, seq, built, n, waits;      /* built: seq + 1 of the message in st_buf */
    uint32_t t0_ms;
    bool done_due;                            /* the "done" text still has to go */
    uint32_t runs, kb;
} ST;
static uint8_t st_buf[1024];

static void st_build(uint32_t seq) {
    uint32_t w = seq;
    for (int i = 0; i < 256; i++) {
        if (i) w = mix32(seq << 8 | (uint32_t)i);
        st_buf[4 * i] = (uint8_t)w; st_buf[4 * i + 1] = (uint8_t)(w >> 8);
        st_buf[4 * i + 2] = (uint8_t)(w >> 16); st_buf[4 * i + 3] = (uint8_t)(w >> 24);
    }
    ST.built = seq + 1;
}

/* {"kb":N} */
static void st_message(int ch, bool text, const void *p, size_t len) {
    (void)ch;
    const char *s = p;
    if (!text || len < 8 || len > 13 || memcmp(s, "{\"kb\":", 6) != 0 || s[len - 1] != '}') return;
    uint32_t kb = 0;
    for (size_t i = 6; i < len - 1; i++) {
        if (s[i] < '0' || s[i] > '9') return;
        kb = kb * 10 + (uint32_t)(s[i] - '0');
    }
    if (!kb || kb > STREAM_MAX_KB) return;
    uint32_t runs = ST.runs, total = ST.kb;
    memset(&ST, 0, sizeof ST);
    ST.runs = runs;
    ST.kb = total;
    ST.left = ST.n = kb;
    ST.t0_ms = port_time_ms();
    ST.runs++;
    LOG("probe: stream %lu KB over the WebSocket", (unsigned long)kb);
}

static void st_unsubscribed(int ch, const char *why) {
    (void)ch; (void)why;
    ST.left = 0;
    ST.done_due = false;
}

static const usbnic_ws_ops_t st_ops = {.message = st_message, .unsubscribed = st_unsubscribed};

static void stream_task(void) {
    while (ST.left) {
        if (ST.built != ST.seq + 1) st_build(ST.seq);
        if (usbnic_ws_send(st_ch, st_buf, sizeof st_buf) != sizeof st_buf) { ST.waits++; return; }
        ST.seq++;
        ST.kb++;
        if (!--ST.left) ST.done_due = true;
    }
    if (ST.done_due) {
        char m[80];
        int n = snprintf(m, sizeof m, "{\"done\":%lu,\"ms\":%lu,\"waits\":%lu}", (unsigned long)ST.n,
                         (unsigned long)(port_time_ms() - ST.t0_ms), (unsigned long)ST.waits);
        if (usbnic_ws_send_text(st_ch, m, (size_t)n)) ST.done_due = false;
    }
}

/* ---- the app ---- */

extern const usbnic_file_t probe_files[];
extern const unsigned probe_files_count;

static void probe_init(void) {
    usbnic_http_static(probe_files, probe_files_count);
    usbnic_http_get("/api/source", get_source);
    usbnic_http_post("/api/sink", &sink_ops, SINK_MAX_BYTES);
    usbnic_action_register(&act_consume);
    usbnic_action_register(&act_wait);
    usbnic_action_register(&act_echo);
    echo_svc = usbnic_tcp_service("echo", ECHO_PORT, &echo_ops);
    st_ch = usbnic_ws_channel("probe.stream", &st_ops);
}

static void probe_task(void) {
    consume_task();
    wait_task();
    stream_task();
}

static void probe_info(json_t *j) {
    json_u32(j, "source_runs", P.source_runs);
    json_u32(j, "sink_runs", P.sink_runs);
    json_u32(j, "sink_aborts", P.sink_aborts);
    json_u32(j, "consume_runs", P.consume_runs);
    json_u32(j, "wait_runs", P.wait_runs);
    json_bool(j, "echo_on", usbnic_tcp_enabled(echo_svc));
    json_u32(j, "echo_conns", E.conns);
    json_u32(j, "echo_bytes", E.bytes);
    json_u32(j, "stream_runs", ST.runs);
    json_u32(j, "stream_kb", ST.kb);
}

const usbnic_app_t usbnic_app = {
    .name = "probe",
    .init = probe_init,
    .task = probe_task,
    .info_json = probe_info,
};
