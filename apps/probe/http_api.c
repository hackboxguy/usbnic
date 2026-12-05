/* SPDX-License-Identifier: Apache-2.0 */
/*
 * probe app: HTTP API on top of lwIP httpd.
 *
 *   GET  /              dashboard (index.shtml, SSI: nonce, token, host, ip, variant)
 *   GET  /api/info      JSON counters                      (custom file)
 *   GET  /api/log       log ring, text                      (custom file)
 *   GET  /api/bbN.txt   flight-recorder slot N boots ago    (custom file, from flash)
 *   GET  /api/source?kb=N   N KB generated pattern, max 4096 (CGI + dynamic read)
 *   POST /api/sink?work=US  discard body; US us of simulated work per KB via the
 *                           TCP window (default 2000, max 16 MB body)
 *   POST /api/csrf-check    200 only with X-Probe-Token + allowed Host/Origin
 *   POST /api/bootsel       same check, then reboot into the UF2 bootloader
 *
 * No response carries Access-Control-* headers. Non-GET/POST methods
 * (e.g. an OPTIONS preflight) get lwIP's 501.
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lwip/apps/fs.h"
#include "lwip/apps/httpd.h"
#include "lwip/pbuf.h"
#include "lwip/stats.h"
#include "lwip/timeouts.h"
#include "pico/stdlib.h"
#include "tusb.h"

#include "blackbox.h"
#include "http_api.h"
#include "http_guard.h"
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
#define HDR_MAX         200

/* ---- SSI: per-boot values embedded in index.shtml ---- */

static const char *ssi_tags[] = {"nonce", "host", "ip", "variant", "token"};

static u16_t ssi_handler(int index, char *insert, int insert_len) {
    const char *v = "";
    switch (index) {
    case 0: v = g_ids.nonce_str; break;
    case 1: v = g_ids.hostname; break;
    case 2: v = g_ids.ip_str; break;
    case 3: v = PROBE_VARIANT_STR; break;
    case 4: v = g_ids.token; break;
    }
    return (u16_t)snprintf(insert, (size_t)insert_len, "%s", v);
}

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

/* ---- response helpers ---- */

/* Own header so the API gets proper status/Content-Type and is never cached. */
static int put_header(char *b, size_t max, const char *status, const char *ctype, int body_len) {
    return snprintf(b, max,
                    "HTTP/1.0 %s\r\nServer: " HTTPD_SERVER_AGENT "\r\n"
                    "Content-Type: %s\r\nContent-Length: %d\r\n"
                    "Cache-Control: no-store\r\n\r\n", status, ctype, body_len);
}

/* Fill file with a malloc'd header+body; body is built by the caller into
 * buf + HDR_MAX first. */
static int finish_file(struct fs_file *file, char *buf, int body_len, const char *status,
                       const char *ctype) {
    char hdr[HDR_MAX];
    int h = put_header(hdr, sizeof hdr, status, ctype, body_len);
    memcpy(buf, hdr, (size_t)h);
    memmove(buf + h, buf + HDR_MAX, (size_t)body_len);
    memset(file, 0, sizeof *file);
    file->data = buf;
    file->len = h + body_len;
    file->index = h + body_len;
    file->flags = FS_FILE_FLAGS_HEADER_INCLUDED;
    return 1;
}

static int json_file(struct fs_file *file, const char *status, const char *fmt, ...) {
    char *buf = malloc(HDR_MAX + 256);
    if (!buf) return 0;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + HDR_MAX, 256, fmt, ap);
    va_end(ap);
    if (n > 255) n = 255;
    return finish_file(file, buf, n, status, "application/json");
}

/* ---- /api/source: deterministic pattern, byte o = lowbias32(o/4) >> 8*(o%4) ---- */

static uint32_t source_kb_req = 1024;     /* set by the CGI right before fs_open */

static inline uint32_t mix32(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static const char *cgi_source(int idx, int n, char *params[], char *values[]) {
    (void)idx;
    source_kb_req = 1024;
    for (int i = 0; i < n; i++)
        if (strcmp(params[i], "kb") == 0) source_kb_req = (uint32_t)strtoul(values[i], NULL, 10);
    if (source_kb_req == 0) source_kb_req = 1;
    if (source_kb_req > SOURCE_MAX_KB) source_kb_req = SOURCE_MAX_KB;
    return "/api/source.bin";
}

static const tCGI cgis[] = {{"/api/source", cgi_source}};

int fs_read_custom(struct fs_file *file, char *buffer, int count) {
    int left = file->len - file->index;
    if (left <= 0) return FS_READ_EOF;
    if (count > left) count = left;
    uint32_t o = (uint32_t)file->index;
    int i = 0;
    while (i < count && (o & 3)) { buffer[i++] = (char)(mix32(o >> 2) >> (8 * (o & 3))); o++; }
    for (; i + 4 <= count; i += 4, o += 4) {          /* one hash per word */
        uint32_t v = mix32(o >> 2);
        buffer[i] = (char)v; buffer[i + 1] = (char)(v >> 8);
        buffer[i + 2] = (char)(v >> 16); buffer[i + 3] = (char)(v >> 24);
    }
    for (; i < count; i++, o++) buffer[i] = (char)(mix32(o >> 2) >> (8 * (o & 3)));
    file->index += count;
    g_stats.last_http_ms = to_ms_since_boot(get_absolute_time());
    return count;
}

/* ---- POST: sink, csrf-check, bootsel ---- */

typedef enum { P_NONE, P_SINK, P_CSRF, P_BOOTSEL } post_kind_t;

static struct {
    void *conn;
    post_kind_t kind;
    bool allowed;               /* csrf/bootsel verdict */
    char why[48];
    uint32_t content_len, bytes, pending, work_us_per_kb;
    uint64_t t_start_us, t_credit_us;
    bool timer_on;
} post;

static struct { uint32_t bytes, ms, kBps, work; bool valid; } sink_last;

/* find header value (case-insensitive name) inside the raw request headers */
static bool csrf_verdict(const char *hdrs, u16_t len, char *why, size_t whymax) {
    const http_guard_t g = {
        .ip = g_ids.ip_str, .hostname = g_ids.hostname, .alias = PROBE_DNS_ALIAS,
        .token_header = PROBE_TOKEN_HEADER, .token = g_ids.token,
    };
    return http_csrf_verdict(&g, hdrs, len, why, whymax);
}

static void sink_ack_timer(void *arg);

static void sink_ack(uint32_t n) {
    while (n && post.conn) {
        u16_t c = (u16_t)(n > 0xF000 ? 0xF000 : n);
        post.pending -= c;
        n -= c;
        httpd_post_data_recved(post.conn, c);   /* may finish the POST */
    }
}

/* simulated work: open the window by 1 KB per work_us_per_kb */
static void sink_ack_timer(void *arg) {
    (void)arg;
    post.timer_on = false;
    if (post.kind != P_SINK || !post.conn || post.pending == 0) return;
    uint64_t now = time_us_64();
    uint64_t allowed = (now - post.t_credit_us) * 1024u / post.work_us_per_kb;
    if (allowed > post.pending) allowed = post.pending;
    if (allowed) {
        post.t_credit_us += allowed * post.work_us_per_kb / 1024u;
        sink_ack((uint32_t)allowed);
    }
    if (post.kind == P_SINK && post.conn && post.pending) {
        post.timer_on = true;
        sys_timeout(1, sink_ack_timer, NULL);
    }
}

err_t httpd_post_begin(void *connection, const char *uri, const char *http_request,
                       u16_t http_request_len, int content_len, char *response_uri,
                       u16_t response_uri_len, u8_t *post_auto_wnd) {
    g_stats.http_reqs++;
    g_stats.last_http_ms = to_ms_since_boot(get_absolute_time());
    if (post.conn) {                              /* one POST at a time */
        LOG("http: POST %s refused, another POST is running", uri);
        snprintf(response_uri, response_uri_len, "/api/busy.json");
        return ERR_INPROGRESS;
    }
    memset(&post, 0, sizeof post);
    post.content_len = (uint32_t)content_len;

    if (strncmp(uri, "/api/sink", 9) == 0 && (uri[9] == 0 || uri[9] == '?')) {
        if ((uint32_t)content_len > SINK_MAX_BYTES) {
            LOG("http: POST /api/sink refused, %d bytes > 16 MB", content_len);
            snprintf(response_uri, response_uri_len, "/api/toolarge.json");
            return ERR_VAL;
        }
        post.work_us_per_kb = 2000;
        const char *w = strstr(uri, "work=");
        if (w) post.work_us_per_kb = (uint32_t)strtoul(w + 5, NULL, 10);
        if (post.work_us_per_kb > 100000) post.work_us_per_kb = 100000;
        post.kind = P_SINK;
        post.conn = connection;
        post.t_start_us = post.t_credit_us = time_us_64();
        *post_auto_wnd = 0;                       /* we open the window ourselves */
        g_stats.sink_runs++;
        LOG("http: POST /api/sink %d bytes, work %lu us/KB", content_len,
            (unsigned long)post.work_us_per_kb);
        return ERR_OK;
    }
    if (strcmp(uri, "/api/csrf-check") == 0 || strcmp(uri, "/api/bootsel") == 0) {
        post.kind = uri[5] == 'c' ? P_CSRF : P_BOOTSEL;
        post.conn = connection;
        post.allowed = csrf_verdict(http_request, http_request_len, post.why, sizeof post.why);
        if (post.allowed) g_stats.csrf_ok++; else g_stats.csrf_reject++;
        char origin[64] = "-", host[64] = "-";
        http_get_header(http_request, http_request_len, "Origin", origin, sizeof origin);
        http_get_header(http_request, http_request_len, "Host", host, sizeof host);
        LOG("http: POST %s -> %s (%s) origin=%s host=%s", uri,
            post.allowed ? "200" : "403", post.why, origin, host);
        return ERR_OK;                            /* body is drained, verdict sent at the end */
    }
    LOG("http: POST %s -> 404", uri);
    return ERR_ARG;
}

err_t httpd_post_receive_data(void *connection, struct pbuf *p) {
    uint16_t n = p->tot_len;
    pbuf_free(p);                                 /* the "work" is the window, not the data */
    if (connection != post.conn) return ERR_OK;
    g_stats.last_http_ms = to_ms_since_boot(get_absolute_time());
    if (post.kind == P_SINK) {
        post.bytes += n;
        post.pending += n;
        if (post.work_us_per_kb == 0) {
            sink_ack(post.pending);
        } else if (!post.timer_on) {
            post.timer_on = true;
            sys_timeout(1, sink_ack_timer, NULL);
        }
    }
    return ERR_OK;
}

void httpd_post_finished(void *connection, char *response_uri, u16_t response_uri_len) {
    if (connection != post.conn) return;
    post_kind_t kind = post.kind;
    post.conn = NULL;
    if (post.timer_on) {
        sys_untimeout(sink_ack_timer, NULL);
        post.timer_on = false;
    }
    if (kind == P_SINK) {
        uint32_t ms = (uint32_t)((time_us_64() - post.t_start_us) / 1000);
        if (post.bytes < post.content_len) {
            g_stats.sink_aborts++;
            LOG("http: sink ABORTED after %lu of %lu bytes", (unsigned long)post.bytes,
                (unsigned long)post.content_len);
            return;                               /* connection is gone */
        }
        sink_last.bytes = post.bytes;
        sink_last.ms = ms ? ms : 1;
        sink_last.kBps = (uint32_t)((uint64_t)post.bytes * 1000 / 1024 / sink_last.ms);
        sink_last.work = post.work_us_per_kb;
        sink_last.valid = true;
        LOG("http: sink done %lu bytes in %lu ms = %lu KB/s", (unsigned long)post.bytes,
            (unsigned long)ms, (unsigned long)sink_last.kBps);
        snprintf(response_uri, response_uri_len, "/api/sink-result.json");
    } else if (kind == P_CSRF) {
        snprintf(response_uri, response_uri_len, post.allowed ? "/api/csrf-ok.json" : "/api/csrf-403.json");
    } else if (kind == P_BOOTSEL) {
        if (post.allowed) {
            LOG("http: bootsel accepted, rebooting to UF2 bootloader");
            g_bootsel_at_ms = to_ms_since_boot(get_absolute_time()) + 300;
            snprintf(response_uri, response_uri_len, "/api/bootsel-ok.json");
        } else {
            snprintf(response_uri, response_uri_len, "/api/csrf-403.json");
        }
    }
}

/* ---- custom files ---- */

int fs_open_custom(struct fs_file *file, const char *name) {
    /* httpd probes /404.html, /404.htm, /404.shtml for its error page */
    if (strncmp(name, "/40", 3) == 0 || strncmp(name, "/50", 3) == 0) return 0;
    g_stats.last_http_ms = to_ms_since_boot(get_absolute_time());

    if (strcmp(name, "/api/info") == 0) {
        g_stats.http_reqs++;
        char *buf = malloc(HDR_MAX + 2048);
        if (!buf) return 0;
        return finish_file(file, buf, build_info(buf + HDR_MAX, 2048), "200 OK", "application/json");
    }
    if (strcmp(name, "/api/log") == 0) {
        g_stats.http_reqs++;
        char *buf = malloc(HDR_MAX + LOGRING_SIZE);
        if (!buf) return 0;
        int n = (int)logring_copy(buf + HDR_MAX, LOGRING_SIZE);
        return finish_file(file, buf, n, "200 OK", "text/plain; charset=utf-8");
    }
    if (strncmp(name, "/api/bb", 7) == 0 && name[7] >= '0' && name[7] <= '3' &&
        strcmp(name + 8, ".txt") == 0) {
        g_stats.http_reqs++;
        const char *d;
        int l;
        uint32_t sess;
        if (!blackbox_get((unsigned)(name[7] - '0'), &d, &l, &sess)) return 0;
        memset(file, 0, sizeof *file);
        file->data = d;                           /* straight from flash */
        file->len = l;
        file->index = l;
        file->flags = FS_FILE_FLAGS_HEADER_PERSISTENT;
        return 1;
    }
    if (strcmp(name, "/api/source.bin") == 0) {
        g_stats.http_reqs++;
        g_stats.source_runs++;
        LOG("http: GET /api/source %lu KB", (unsigned long)source_kb_req);
        memset(file, 0, sizeof *file);
        file->data = NULL;                        /* -> fs_read_custom */
        file->len = (int)(source_kb_req * 1024);
        file->index = 0;
        file->flags = FS_FILE_FLAGS_HEADER_PERSISTENT;   /* Content-Length */
        return 1;
    }
    /* POST responses */
    if (strcmp(name, "/api/sink-result.json") == 0)
        return json_file(file, "200 OK", "{\"bytes\":%lu,\"ms\":%lu,\"kBps\":%lu,\"work_us_per_kb\":%lu}",
                         (unsigned long)sink_last.bytes, (unsigned long)sink_last.ms,
                         (unsigned long)sink_last.kBps, (unsigned long)sink_last.work);
    if (strcmp(name, "/api/csrf-ok.json") == 0)
        return json_file(file, "200 OK", "{\"ok\":true}");
    if (strcmp(name, "/api/csrf-403.json") == 0)
        return json_file(file, "403 Forbidden", "{\"ok\":false,\"why\":\"%s\"}", post.why);
    if (strcmp(name, "/api/bootsel-ok.json") == 0)
        return json_file(file, "200 OK", "{\"ok\":true,\"rebooting\":\"bootsel\"}");
    if (strcmp(name, "/api/busy.json") == 0)
        return json_file(file, "503 Service Unavailable", "{\"ok\":false,\"why\":\"busy\"}");
    if (strcmp(name, "/api/toolarge.json") == 0)
        return json_file(file, "413 Payload Too Large", "{\"ok\":false,\"why\":\"max 16 MB\"}");

    g_stats.http_reqs++;
    LOG("http: GET %s", name);
    return 0;                                     /* static files from fsdata */
}

void fs_close_custom(struct fs_file *file) {
    uintptr_t a = (uintptr_t)file->data;
    if (a == 0) return;                                                   /* generated */
    if (a >= XIP_BASE && a < XIP_BASE + PICO_FLASH_SIZE_BYTES) return;   /* flash slot */
    free((void *)file->data);
    file->data = NULL;
}

void http_api_init(void) {
    http_set_ssi_handler(ssi_handler, ssi_tags, (int)(sizeof ssi_tags / sizeof ssi_tags[0]));
    http_set_cgi_handlers(cgis, 1);
    httpd_init();
    LOG("http: listening on %s:80", g_ids.ip_str);
}
