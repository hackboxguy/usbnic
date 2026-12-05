/* SPDX-License-Identifier: Apache-2.0 */
/* Core HTTP API, the same for every app:
 *
 *   GET  /api/session       per-boot token, names, nonce, address the browser is seen at
 *   GET  /api/info          core counters + "app":{...} from the app's info_json()
 *   GET  /api/log           log ring, text
 *   GET  /api/bbN.txt       flight-recorder slot N boots ago (from flash)
 *   POST /api/csrf-check    200 once the guard passed (the page's CSRF self-test)
 *   POST /api/bootsel       app shutdown(), then reboot into the UF2 bootloader
 *   actions and jobs: action.c
 *
 * The server checks Host on every request and token + Origin on every POST.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lwip/ip4_addr.h"
#include "lwip/stats.h"
#include "pico/stdlib.h"
#include "tusb.h"

#include "blackbox.h"
#include "core_api.h"
#include "logring.h"
#include "net_glue.h"
#include "stats.h"
#include "usbnic/app.h"
#include "usbnic_config.h"
#include "usbnic_version.h"
#include "usbtrace.h"

uint32_t g_bootsel_at_ms;
extern uint32_t g_ncm_in_busy_us, g_ncm_in_xfers, g_ncm_in_bytes;

#define INFO_MAX 3072

static const char *const net_state_name[] = {"down", "usb_mounted", "link_up", "leased"};

static void json_error(usbnic_req_t *r, int status, const char *why) {
    usbnic_resp_printf(r, status, "application/json", "{\"ok\":false,\"why\":\"%s\"}", why);
}

/* ---- GET /api/session ---- */

static void get_session(usbnic_req_t *r) {
    char peer[16];
    ip4_addr_t a = {.addr = usbnic_req_peer_ip(r)};
    ip4addr_ntoa_r(&a, peer, sizeof peer);
    usbnic_resp_printf(r, 200, "application/json",
        "{\"api\":%d,\"app\":\"%s\",\"token\":\"%s\",\"token_header\":\"%s\",\"host\":\"%s\","
        "\"alias\":\"%s\",\"ip\":\"%s\",\"variant\":\"%s\",\"nonce\":\"%s\",\"seen_from\":\"%s\"}",
        USBNIC_API_VERSION, usbnic_app.name, g_ids.token, PROBE_TOKEN_HEADER, g_ids.hostname,
        PROBE_DNS_ALIAS, g_ids.ip_str, PROBE_VARIANT_STR, g_ids.nonce_str, peer);
}

/* ---- GET /api/info ---- */

static void info_core(json_t *j) {
    json_u32(j, "api", USBNIC_API_VERSION);
    json_str(j, "fw_variant", PROBE_VARIANT_STR);
    json_str(j, "fw_build", USBNIC_VERSION);
    json_str(j, "build_date", USBNIC_SOURCE_DATE);
    json_str(j, "board", USBNIC_BOARD_NAME);
    json_str(j, "chip", USBNIC_CHIP_NAME);
    json_str(j, "uid", g_ids.uid_str);
    json_str(j, "hostname", g_ids.hostname);
    json_str(j, "ip", g_ids.ip_str);
    json_str(j, "host_ip", g_ids.host_ip_str);
    json_str(j, "nonce", g_ids.nonce_str);
    json_str(j, "reset_reason", g_ids.reset_reason);
    json_u32(j, "uptime_s", to_ms_since_boot(get_absolute_time()) / 1000);
    json_str(j, "net_state", net_state_name[usbnic_net_state()]);
    json_u32(j, "usb_config", g_stats.usb_config);
    json_bool(j, "mounted", tud_mounted());
    json_u32(j, "usb_mounts", g_stats.usb_mounts);
    json_u32(j, "dhcp_leases", g_stats.dhcp_leases);
    json_bool(j, "lease_active", g_stats.lease_active);
    json_u32(j, "dns_q_total", g_stats.dns_q_total);
    json_u32(j, "dns_q_own", g_stats.dns_q_own);
    json_u32(j, "dns_q_other", g_stats.dns_q_other);
    json_arr(j, "dns_other_last");                      /* newest first */
    for (int i = 0; i < 8; i++) {
        const char *s = g_stats.dns_other[(g_stats.dns_other_head + 7 - i) % 8];
        if (s[0]) json_str(j, NULL, s);
    }
    json_arr_end(j);
    json_str(j, "ncm_profile", g_ncm_profile_name);
    json_u32(j, "bb_session", g_bb_session);
    json_u32(j, "bb_writes", g_bb_writes);
    json_u32(j, "usb_stalls", g_usb_stalls);
    json_u32(j, "ncm_req_ok", g_stats.ncm_req_ok);
    json_u32(j, "ncm_req_stall", g_stats.ncm_req_stall);
    json_u32(j, "mdns_rx", g_stats.mdns_rx);
    json_u32(j, "ipv6_drops", g_stats.ipv6_drops);
    json_u32(j, "http_reqs", g_stats.http_reqs);
    json_u32(j, "rx_pkts", g_stats.rx_pkts);
    json_u32(j, "tx_pkts", g_stats.tx_pkts);
    json_u32(j, "tx_drops", g_stats.tx_drops);
    json_u32(j, "pbuf_fail", g_stats.pbuf_fail);
    json_u32(j, "lwip_mem_used", lwip_stats.mem.used);
    json_u32(j, "lwip_mem_max", lwip_stats.mem.max);
    json_u32(j, "lwip_mem_avail", lwip_stats.mem.avail);
    json_u32(j, "csrf_ok", g_stats.csrf_ok);
    json_u32(j, "csrf_reject", g_stats.csrf_reject);
    json_u32(j, "txq_max", g_stats.txq_max);
    json_u32(j, "txq_spills", g_stats.txq_spills);
    json_u32(j, "loops_per_s", g_stats.loops_per_s);
    json_u32(j, "loop_max_us", g_stats.loop_max_us);
    json_arr(j, "loop_part_max");
    for (int i = 0; i < 8; i++) json_u32(j, NULL, g_stats.loop_part_max[i]);
    json_arr_end(j);
    json_u32(j, "in_busy_ms", g_ncm_in_busy_us / 1000);
    json_u32(j, "in_xfers", g_ncm_in_xfers);
    json_u32(j, "in_bytes", g_ncm_in_bytes);
    json_u32(j, "http_conns", g_http_stats.conns);
    json_u32(j, "http_conns_max", g_http_stats.conns_max);
    json_u32(j, "http_refused", g_http_stats.refused);
    json_u32(j, "http_host_reject", g_http_stats.host_reject);
    json_u32(j, "http_stalled", g_http_stats.stalled);
    json_bool(j, "app_busy", usbnic_app_busy());
}

static void get_info(usbnic_req_t *r) {
    char *b = malloc(INFO_MAX);
    if (!b) { json_error(r, 503, "memory"); return; }
    json_t j;
    json_init(&j, b, INFO_MAX);
    json_obj(&j, NULL);
    info_core(&j);
    json_obj(&j, "app");
    json_str(&j, "name", usbnic_app.name);
    if (usbnic_app.info_json) usbnic_app.info_json(&j);
    json_obj_end(&j);
    json_obj_end(&j);
    if (!json_ok(&j)) {
        free(b);
        LOG("http: /api/info does not fit in %u bytes", (unsigned)INFO_MAX);
        json_error(r, 500, "info too large");
        return;
    }
    usbnic_resp_owned(r, 200, "application/json", b, (uint32_t)j.len);
}

/* ---- GET /api/log, /api/bbN.txt ---- */

static void get_log(usbnic_req_t *r) {
    char *b = malloc(LOGRING_SIZE);
    if (!b) { json_error(r, 503, "memory"); return; }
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
    if (!(p[7] >= '0' && p[7] <= '3' && strcmp(p + 8, ".txt") == 0)) { json_error(r, 404, "not found"); return; }
    if (!blackbox_get((unsigned)(p[7] - '0'), &d, &l, &sess, &up)) { json_error(r, 404, "empty slot"); return; }
    /* one bb download at a time is enough for a diagnostic file */
    bb_out.data = d;
    bb_out.line_len = (uint32_t)snprintf(bb_out.line, sizeof bb_out.line,
        "# flight recorder: boot session %lu, snapshot at %lu.%03lu s\n",
        (unsigned long)sess, (unsigned long)(up / 1000), (unsigned long)(up % 1000));
    usbnic_resp_stream(r, 200, "text/plain; charset=utf-8", bb_out.line_len + (uint32_t)l, fill_bb);
}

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

static http_guard_t guard;

void core_api_init(void) {
    guard = (http_guard_t){
        .ip = g_ids.ip_str, .hostname = g_ids.hostname, .alias = PROBE_DNS_ALIAS,
        .token_header = PROBE_TOKEN_HEADER, .token = g_ids.token,
    };
    usbnic_http_get("/api/session", get_session);
    usbnic_http_get("/api/info", get_info);
    usbnic_http_get("/api/log", get_log);
    usbnic_http_get("/api/bb*", get_bb);
    usbnic_http_post("/api/csrf-check", &csrf_ops, 1024);
    usbnic_http_post("/api/bootsel", &bootsel_ops, 1024);
    action_api_init();
}

void core_api_listen(void) {
    usbnic_http_init(&guard, 80);
    LOG("http: listening on %s:80", g_ids.ip_str);
}
