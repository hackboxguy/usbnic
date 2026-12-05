/* SPDX-License-Identifier: Apache-2.0 */
/*
 * probe app: HTTP API on the core HTTP server (core/http/http_server.h).
 *
 *   GET  /, /app.js, /style.css   page (static, embedded)
 *   GET  /api/session       per-boot token, names, nonce, address the browser is seen at
 *   GET  /api/info          JSON counters
 *   GET  /api/log           log ring, text
 *   GET  /api/bbN.txt       flight-recorder slot N boots ago (from flash)
 *   GET  /api/source?kb=N   N KB generated pattern, max 4096
 *   POST /api/sink?work=US  discard body; US us of simulated work per KB via the
 *                           TCP window (default 2000, max 16 MB body)
 *   POST /api/csrf-check    200 (the core's guard already checked token/Host/Origin)
 *   POST /api/bootsel       same, then reboot into the UF2 bootloader
 *
 * The core checks Host on every request and token + Origin on every POST.
 * No response carries Access-Control-* headers.
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lwip/def.h"
#include "lwip/ip4_addr.h"
#include "lwip/stats.h"
#include "lwip/timeouts.h"
#include "pico/stdlib.h"
#include "tusb.h"

#include "blackbox.h"
#include "http_api.h"
#include "http_server.h"
#include "logring.h"
#include "net_glue.h"
#include "usbnic_config.h"
#include "stats.h"
#include "usbtrace.h"
#include "usbnic_version.h"

uint32_t g_bootsel_at_ms;
extern uint32_t g_ncm_in_busy_us, g_ncm_in_xfers, g_ncm_in_bytes;

#define SOURCE_MAX_KB   4096
#define SINK_MAX_BYTES  (16u * 1024 * 1024)

/* ---- /api/info ---- */

static int build_info(char *b, size_t max) {
    uint32_t up = to_ms_since_boot(get_absolute_time()) / 1000;
    int n = snprintf(b, max,
        "{\"fw_variant\":\"%s\",\"fw_build\":\"%s\",\"build_date\":\"%s\","
        "\"board\":\"" USBNIC_BOARD_NAME "\",\"chip\":\"" USBNIC_CHIP_NAME "\",\"uid\":\"%s\",\"hostname\":\"%s\","
        "\"ip\":\"%s\",\"host_ip\":\"%s\",\"nonce\":\"%s\",\"reset_reason\":\"%s\","
        "\"uptime_s\":%lu,\"usb_config\":%u,\"mounted\":%s,\"usb_mounts\":%lu,"
        "\"dhcp_leases\":%lu,\"lease_active\":%s,"
        "\"dns_q_total\":%lu,\"dns_q_own\":%lu,\"dns_q_other\":%lu,\"dns_other_last\":[",
        PROBE_VARIANT_STR, USBNIC_VERSION, USBNIC_SOURCE_DATE,
        g_ids.uid_str, g_ids.hostname, g_ids.ip_str, g_ids.host_ip_str, g_ids.nonce_str,
        g_ids.reset_reason, (unsigned long)up, (unsigned)g_stats.usb_config,
        tud_mounted() ? "true" : "false", (unsigned long)g_stats.usb_mounts,
        (unsigned long)g_stats.dhcp_leases, g_stats.lease_active ? "true" : "false",
        (unsigned long)g_stats.dns_q_total, (unsigned long)g_stats.dns_q_own,
        (unsigned long)g_stats.dns_q_other);
    /* newest first */
    int first = 1;
    for (int i = 0; i < 8 && n < (int)max - 64; i++) {
        const char *s = g_stats.dns_other[(g_stats.dns_other_head + 7 - i) % 8];
        if (!s[0]) continue;
        n += snprintf(b + n, max - n, "%s\"%s\"", first ? "" : ",", s);
        first = 0;
    }
    n += snprintf(b + n, max - n,
        "],\"ncm_profile\":\"%s\",\"bb_session\":%lu,\"bb_writes\":%lu,\"usb_stalls\":%lu,\"ncm_req_ok\":%lu,\"ncm_req_stall\":%lu,\"mdns_rx\":%lu,\"ipv6_drops\":%lu,\"http_reqs\":%lu,"
        "\"rx_pkts\":%lu,\"tx_pkts\":%lu,\"tx_drops\":%lu,\"pbuf_fail\":%lu,"
        "\"lwip_mem_used\":%u,\"lwip_mem_max\":%u,\"lwip_mem_avail\":%u,"
        "\"csrf_ok\":%lu,\"csrf_reject\":%lu,\"source_runs\":%lu,\"sink_runs\":%lu,"
        "\"sink_aborts\":%lu,\"txq_max\":%lu,\"loops_per_s\":%lu,\"loop_max_us\":%lu,"
        "\"loop_part_max\":[%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu],"
        "\"in_busy_ms\":%lu,\"in_xfers\":%lu,\"in_bytes\":%lu}",
        g_ncm_profile_name,
        (unsigned long)g_bb_session, (unsigned long)g_bb_writes, (unsigned long)g_usb_stalls,
        (unsigned long)g_stats.ncm_req_ok, (unsigned long)g_stats.ncm_req_stall,
        (unsigned long)g_stats.mdns_rx, (unsigned long)g_stats.ipv6_drops,
        (unsigned long)g_stats.http_reqs, (unsigned long)g_stats.rx_pkts,
        (unsigned long)g_stats.tx_pkts, (unsigned long)g_stats.tx_drops,
        (unsigned long)g_stats.pbuf_fail, (unsigned)lwip_stats.mem.used,
        (unsigned)lwip_stats.mem.max, (unsigned)lwip_stats.mem.avail,
        (unsigned long)g_stats.csrf_ok, (unsigned long)g_stats.csrf_reject,
        (unsigned long)g_stats.source_runs, (unsigned long)g_stats.sink_runs,
        (unsigned long)g_stats.sink_aborts, (unsigned long)g_stats.txq_max,
        (unsigned long)g_stats.loops_per_s, (unsigned long)g_stats.loop_max_us,
        (unsigned long)g_stats.loop_part_max[0], (unsigned long)g_stats.loop_part_max[1],
        (unsigned long)g_stats.loop_part_max[2], (unsigned long)g_stats.loop_part_max[3],
        (unsigned long)g_stats.loop_part_max[4], (unsigned long)g_stats.loop_part_max[5],
        (unsigned long)g_stats.loop_part_max[6], (unsigned long)g_stats.loop_part_max[7],
        (unsigned long)(g_ncm_in_busy_us / 1000), (unsigned long)g_ncm_in_xfers, (unsigned long)g_ncm_in_bytes);
    return n < (int)max ? n : (int)max - 1;
}

/* ---- GET ---- */

static void get_info(usbnic_req_t *r) {
    char *b = malloc(2048);
    if (!b) { usbnic_resp_printf(r, 503, "application/json", "{\"ok\":false,\"why\":\"memory\"}"); return; }
    usbnic_resp_owned(r, 200, "application/json", b, (uint32_t)build_info(b, 2048));
}

static void get_session(usbnic_req_t *r) {
    char peer[16];
    ip4_addr_t a = {.addr = usbnic_req_peer_ip(r)};
    ip4addr_ntoa_r(&a, peer, sizeof peer);
    usbnic_resp_printf(r, 200, "application/json",
        "{\"token\":\"%s\",\"host\":\"%s\",\"ip\":\"%s\",\"variant\":\"%s\",\"nonce\":\"%s\","
        "\"seen_from\":\"%s\"}",
        g_ids.token, g_ids.hostname, g_ids.ip_str, PROBE_VARIANT_STR, g_ids.nonce_str, peer);
}

static void get_log(usbnic_req_t *r) {
    char *b = malloc(LOGRING_SIZE);
    if (!b) { usbnic_resp_printf(r, 503, "application/json", "{\"ok\":false,\"why\":\"memory\"}"); return; }
    usbnic_resp_owned(r, 200, "text/plain; charset=utf-8", b, (uint32_t)logring_copy(b, LOGRING_SIZE));
}

/* flight-recorder slots are copied out of flash (bb0 may be rewritten while
 * sent), after a first line saying which boot and when the snapshot was taken */
static struct { const char *data; char line[72]; uint32_t line_len; } bb_out;

static size_t fill_bb(usbnic_req_t *r, uint8_t *dst, size_t max, uint32_t off) {
    (void)r;
    size_t n = 0;
    if (off < bb_out.line_len) {
        n = bb_out.line_len - off < max ? bb_out.line_len - off : max;
        memcpy(dst, bb_out.line + off, n);
    }
    if (n < max) memcpy(dst + n, bb_out.data + (off + n - bb_out.line_len), max - n);
    return max;
}

static void get_bb(usbnic_req_t *r) {
    const char *p = usbnic_req_path(r);       /* /api/bbN.txt */
    const char *d;
    int l;
    uint32_t sess, up;
    if (!(p[7] >= '0' && p[7] <= '3' && strcmp(p + 8, ".txt") == 0)) {
        usbnic_resp_printf(r, 404, "application/json", "{\"ok\":false,\"why\":\"not found\"}");
        return;
    }
    if (!blackbox_get((unsigned)(p[7] - '0'), &d, &l, &sess, &up)) {
        usbnic_resp_printf(r, 404, "application/json", "{\"ok\":false,\"why\":\"empty slot\"}");
        return;
    }
    /* one bb download at a time is enough for a diagnostic file */
    bb_out.data = d;
    bb_out.line_len = (uint32_t)snprintf(bb_out.line, sizeof bb_out.line,
        "# flight recorder: boot session %lu, snapshot at %lu.%03lu s\n",
        (unsigned long)sess, (unsigned long)(up / 1000), (unsigned long)(up % 1000));
    usbnic_resp_stream(r, 200, "text/plain; charset=utf-8", bb_out.line_len + (uint32_t)l, fill_bb);
}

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
    g_stats.last_http_ms = to_ms_since_boot(get_absolute_time());
    return count;
}

static void get_source(usbnic_req_t *r) {
    char v[12];
    uint32_t kb = 1024;
    if (usbnic_req_param(r, "kb", v, sizeof v)) kb = (uint32_t)strtoul(v, NULL, 10);
    if (kb == 0) kb = 1;
    if (kb > SOURCE_MAX_KB) kb = SOURCE_MAX_KB;
    g_stats.source_runs++;
    LOG("http: GET /api/source %lu KB", (unsigned long)kb);
    usbnic_resp_stream(r, 200, "application/octet-stream", kb * 1024, fill_source);
}

/* ---- POST /api/sink: the "work" is the TCP window, not the data ---- */

static struct {
    usbnic_req_t *conn;
    uint32_t content_len, bytes, work_us_per_kb;
    uint64_t t_start_us, t_credit_us;
    bool timer_on;
} sink;

static struct { uint32_t bytes, ms, kBps, work; } sink_last;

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
    if (usbnic_req_param(r, "work", v, sizeof v)) sink.work_us_per_kb = (uint32_t)strtoul(v, NULL, 10);
    if (sink.work_us_per_kb > 100000) sink.work_us_per_kb = 100000;
    sink.conn = r;
    sink.content_len = len;
    sink.t_start_us = sink.t_credit_us = time_us_64();
    g_stats.sink_runs++;
    LOG("http: POST /api/sink %lu bytes, work %lu us/KB", (unsigned long)len,
        (unsigned long)sink.work_us_per_kb);
    return 0;
}

/* simulated work: accept 1 KB per work_us_per_kb; the core keeps the TCP
 * window closed for the rest until the timer resumes the request */
static size_t sink_data(usbnic_req_t *r, const void *p, size_t len) {
    (void)r; (void)p;
    g_stats.last_http_ms = to_ms_since_boot(get_absolute_time());
    size_t n = len;
    if (sink.work_us_per_kb) {
        uint64_t now = time_us_64();
        uint64_t allowed = (now - sink.t_credit_us) * 1024u / sink.work_us_per_kb;
        if (allowed < n) n = (size_t)allowed;
        sink.t_credit_us += (uint64_t)n * sink.work_us_per_kb / 1024u;
        if (n < len && !sink.timer_on) {
            sink.timer_on = true;
            sys_timeout(1, sink_timer, NULL);
        }
    }
    sink.bytes += (uint32_t)n;
    return n;
}

static void sink_end(usbnic_req_t *r, bool complete) {
    uint32_t ms = (uint32_t)((time_us_64() - sink.t_start_us) / 1000);
    if (sink.timer_on) { sys_untimeout(sink_timer, NULL); sink.timer_on = false; }
    sink.conn = NULL;
    if (!complete) {
        g_stats.sink_aborts++;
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

/* ---- POST /api/csrf-check, /api/bootsel: the guard has already passed ---- */

static void csrf_end(usbnic_req_t *r, bool complete) {
    if (complete) usbnic_resp_printf(r, 200, "application/json", "{\"ok\":true}");
}

static void bootsel_end(usbnic_req_t *r, bool complete) {
    if (!complete) return;
    LOG("http: bootsel accepted, rebooting to UF2 bootloader");
    g_bootsel_at_ms = to_ms_since_boot(get_absolute_time()) + 300;
    usbnic_resp_printf(r, 200, "application/json", "{\"ok\":true,\"rebooting\":\"bootsel\"}");
}

static const usbnic_post_ops_t csrf_ops = {NULL, NULL, csrf_end};
static const usbnic_post_ops_t bootsel_ops = {NULL, NULL, bootsel_end};

/* ---- init ---- */

extern const usbnic_file_t probe_files[];
extern const unsigned probe_files_count;

static http_guard_t guard;

void http_api_init(void) {
    guard = (http_guard_t){
        .ip = g_ids.ip_str, .hostname = g_ids.hostname, .alias = PROBE_DNS_ALIAS,
        .token_header = PROBE_TOKEN_HEADER, .token = g_ids.token,
    };
    usbnic_http_static(probe_files, probe_files_count);
    usbnic_http_get("/api/session", get_session);
    usbnic_http_get("/api/info", get_info);
    usbnic_http_get("/api/log", get_log);
    usbnic_http_get("/api/bb*", get_bb);
    usbnic_http_get("/api/source", get_source);
    usbnic_http_post("/api/sink", &sink_ops, SINK_MAX_BYTES);
    usbnic_http_post("/api/csrf-check", &csrf_ops, 1024);
    usbnic_http_post("/api/bootsel", &bootsel_ops, 1024);
    usbnic_http_init(&guard, 80);
    LOG("http: listening on %s:80", g_ids.ip_str);
}
