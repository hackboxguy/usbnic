/* SPDX-License-Identifier: Apache-2.0 */
/* Core HTTP API, the same for every app:
 *
 *   GET  /api/session       per-boot token, names, nonce, address the browser is seen at
 *   GET  /api/info          core counters + "app":{...} from the app's info_json()
 *   GET  /api/log           log ring, text
 *   GET  /api/bbN.txt       flight-recorder slot N boots ago (from flash)
 *   POST /api/csrf-check    200 once the guard passed (the page's CSRF self-test)
 *   POST /api/bootsel       app shutdown(), then reboot into the UF2 bootloader
 *   POST /api/diag/reset-max  restart the high-water marks in /api/info (tests
 *                           measure the peak of one section at a time)
 *   POST /api/diag/usb-reconnect  leave the bus for 0.5 s and come back: the
 *                           host sees an unplug and a new device (tests of
 *                           what an unplug does, without cutting power)
 *   GET  /api/ws            the WebSocket stream (core/ws, usbnic/ws.h)
 *   actions and jobs: action.c; firmware update (/api/fw): fwupdate.c
 *
 * The server checks Host on every request and token + Origin on every POST.
 */
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lwip/ip4_addr.h"
#include "lwip/stats.h"
#include "tusb.h"

#include "blackbox.h"
#include "exp_split.h"
#include "core_api.h"
#include "logring.h"
#include "net_glue.h"
#include "stats.h"
#include "tcp_service.h"
#include "usbnic/app.h"
#include "usbnic/port.h"
#include "usbnic_config.h"
#include "usbnic_version.h"
#include "usbtrace.h"
#include "lwip/timeouts.h"
#include "ws_server.h"

uint32_t g_bootsel_at_ms;
const char *usbnic_usb_layout(void);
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
        USBNIC_API_VERSION, usbnic_app.name, g_ids.token, USBNIC_TOKEN_HEADER, g_ids.hostname,
        USBNIC_DNS_ALIAS, g_ids.ip_str, PROBE_VARIANT_STR, g_ids.nonce_str, peer);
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
    json_u32(j, "uptime_s", port_time_ms() / 1000);
    json_str(j, "net_state", net_state_name[usbnic_net_state()]);
    json_u32(j, "usb_config", g_stats.usb_config);
    json_str(j, "usb_layout", usbnic_usb_layout());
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
    json_u32(j, "bb_slots", blackbox_slots());           /* /api/bb0.txt .. bb<n-1>.txt */
#ifdef USBNIC_EXP_INFOSPLIT
    {   /* experiment: the previous /api/info pass, us since part 2 began (0 = not reached in it) */
        static const char *const names[XS_N] = {"recv", "head", "hparse", "host", "parsed", "alloc", "core", "app",
                                                "queued", "written", "output", "freed"};
        json_obj(j, "exp_info_split");
        for (int i = 0; i < XS_N; i++) json_u32(j, names[i], g_xs_last.mark[i]);
        json_u32(j, "pass_us", g_xs_last.pass_us);
        json_u32(j, "frames", g_xs_last.frames);
        json_u32(j, "link_n", g_xs_last.link_n);
        json_u32(j, "link_us", g_xs_last.link_us);
        json_u32(j, "link_max_us", g_xs_last.link_max_us);
        json_u32(j, "link_spins", g_xs_last.link_spins);
        json_u32(j, "link_queued", g_xs_last.link_queued);
        json_u32(j, "n", g_xs.n);
        json_u32(j, "other_max_us", g_xs.other_max_us);   /* longest part-2 pass without /api/info */
        json_obj_end(j);
    }
#endif
    json_obj(j, "rec_quiet");                            /* usbnic_set_quiet_wanted */
    json_bool(j, "wanted", usbnic_quiet_wanted());
    json_bool(j, "held", g_quiet.held);                  /* a recorder write is waiting for it */
    json_u32(j, "deferred", g_quiet.deferred);           /* writes it held off */
    json_u32(j, "forced", g_quiet.forced_n);             /* writes the cap let through */
    json_obj_end(j);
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
    json_u32(j, "rx_rescues", g_stats.rx_rescues);
    json_u32(j, "lwip_mem_used", lwip_stats.mem.used);
    json_u32(j, "lwip_mem_max", lwip_stats.mem.max);
    json_u32(j, "lwip_mem_avail", lwip_stats.mem.avail);
    struct mallinfo mi = mallinfo();
    json_u32(j, "heap_used", (uint32_t)mi.uordblks);     /* C heap (malloc) in use */
    json_u32(j, "heap_arena", (uint32_t)mi.arena);       /* C heap taken from RAM: its high-water mark */
    json_u32(j, "csrf_ok", g_stats.csrf_ok);
    json_u32(j, "csrf_reject", g_stats.csrf_reject);
    json_u32(j, "txq_max", g_stats.txq_max);
    json_u32(j, "txq_spills", g_stats.txq_spills);
    json_u32(j, "loops_per_s", g_stats.loops_per_s);
    json_u32(j, "loop_max_us", g_stats.loop_max_us);
    json_u32(j, "usb_evt_lat_max_us", g_stats.usb_evt_lat_max_us);
    json_arr(j, "usb_evt_lat_hist");            /* < 100 us, < 1 ms, < 10 ms, more */
    for (int i = 0; i < 4; i++) json_u32(j, NULL, g_stats.usb_evt_lat_hist[i]);
    json_arr_end(j);
    json_arr(j, "loop_part_max");
    for (int i = 0; i < LOOP_PARTS; i++) json_u32(j, NULL, g_stats.loop_part_max[i]);
    json_arr_end(j);
    json_u32(j, "in_busy_ms", g_ncm_in_busy_us / 1000);
    json_u32(j, "in_xfers", g_ncm_in_xfers);
    json_u32(j, "in_bytes", g_ncm_in_bytes);
    json_u32(j, "http_conns", g_http_stats.conns);
    json_u32(j, "http_conns_max", g_http_stats.conns_max);
    json_u32(j, "http_refused", g_http_stats.refused);
    json_u32(j, "http_evicted", g_http_stats.evicted);   /* idle keep-alive closed for a new connection */
    json_u32(j, "http_host_reject", g_http_stats.host_reject);
    json_u32(j, "http_held_refused", g_http_stats.held_refused);   /* a segment refused for now: input held at its limit */
    json_u32(j, "http_stalled", g_http_stats.stalled);
    json_u32(j, "http_mem_waits", g_http_stats.mem_waits);
    json_u32(j, "log_irq_drops", g_log_irq_drops);
    json_bool(j, "app_busy", usbnic_app_busy());
    json_u32(j, "busy_toggles", usbnic_busy_toggles());     /* busy periods since boot; the log has a few */
    ws_info(j);                                 /* the WebSocket stream */
    json_arr(j, "tcp");                         /* raw TCP services (usbnic/tcp.h) */
    for (int i = 0; i < tcp_services_count(); i++) {
        tcp_svc_info_t t;
        tcp_service_info(i, &t);
        json_obj(j, NULL);
        json_str(j, "name", t.name);
        json_u32(j, "port", t.port);
        json_bool(j, "on", t.on);
        json_bool(j, "connected", t.connected);
        json_u32(j, "accepted", t.st.accepted);
        json_u32(j, "refused_peer", t.st.refused_peer);
        json_u32(j, "refused_busy", t.st.refused_busy);
        json_u32(j, "http_rejected", t.st.http_rejected);
        json_u32(j, "undecided", t.st.undecided);
        json_u32(j, "silent", t.st.silent);
        json_u32(j, "replaced", t.st.replaced);
        json_u32(j, "held_refused", t.st.held_refused);
        json_u32(j, "close_unsent", t.st.close_unsent);
        json_u32(j, "rx", t.st.rx);
        json_u32(j, "tx", t.st.tx);
        json_obj_end(j);
    }
    json_arr_end(j);
}

static void get_info(usbnic_req_t *r) {
    XS_INFO();
    char *b = malloc(INFO_MAX);
    if (!b) { json_error(r, 503, "memory"); return; }
    XS_MARK(XS_ALLOC);
    json_t j;
    json_init(&j, b, INFO_MAX);
    json_obj(&j, NULL);
    info_core(&j);
    XS_MARK(XS_CORE);
    json_obj(&j, "app");
    json_str(&j, "name", usbnic_app.name);
    if (usbnic_app.info_json) usbnic_app.info_json(&j);
    json_obj_end(&j);
    XS_MARK(XS_APP);
    json_obj_end(&j);
    if (!json_ok(&j)) {
        free(b);
        LOG("http: /api/info does not fit in %u bytes", (unsigned)INFO_MAX);
        json_error(r, 500, "info too large");
        return;
    }
    usbnic_resp_owned(r, 200, "application/json", b, (uint32_t)j.len);
    XS_MARK(XS_QUEUED);
}

/* ---- GET /api/log, /api/bbN.txt ---- */

/* /api/log streams the ring without a copy: the request context holds the
 * absolute log position where the response starts. Bytes overwritten while
 * the download runs (a busy log, a slow client) are sent as '~'. */
static size_t fill_log(usbnic_req_t *r, uint8_t *dst, size_t max, uint32_t off) {
    uint32_t start = (uint32_t)(uintptr_t)usbnic_req_ctx(r);
    size_t n = logring_read(start + off, (char *)dst, max);
    if (n < max) memset(dst + n, '~', max - n);
    return max;
}

static void get_log(usbnic_req_t *r) {
    uint32_t n = (uint32_t)logring_used();
    usbnic_req_set_ctx(r, (void *)(uintptr_t)(logring_total() - n));
    usbnic_resp_stream(r, 200, "text/plain; charset=utf-8", n, fill_log);
}

/* Flight-recorder slots are read from flash through the port, after a first
 * line saying which boot and when the snapshot was taken. No shared state:
 * the request context holds the slot number and boot session, and every
 * fill reads the slot again, so concurrent downloads cannot mix. If the slot
 * no longer holds that boot's snapshot (bb0 rewritten meanwhile), the rest
 * is sent as spaces. */
static int bb_line(char *line, size_t max, uint32_t sess, uint32_t up) {
    return snprintf(line, max, "# flight recorder: boot session %lu, snapshot at %lu.%03lu s\n",
                    (unsigned long)sess, (unsigned long)(up / 1000), (unsigned long)(up % 1000));
}

#define BB_CTX(n, sess) ((void *)(uintptr_t)(((sess) << 3) | (n)))

static size_t fill_bb(usbnic_req_t *r, uint8_t *dst, size_t max, uint32_t off) {
    uintptr_t ctx = (uintptr_t)usbnic_req_ctx(r);
    unsigned n = (unsigned)(ctx & 7);
    uint32_t want = (uint32_t)(ctx >> 3), len, sess, up;
    char line[72];
    if (!blackbox_get(n, &len, &sess, &up) || sess != want) {
        memset(dst, ' ', max);                       /* slot changed under us */
        return max;
    }
    uint32_t ll = (uint32_t)bb_line(line, sizeof line, sess, up);
    size_t k = 0;
    if (off < ll) {
        k = ll - off < max ? ll - off : max;
        memcpy(dst, line + off, k);
    }
    uint32_t doff = off + (uint32_t)k - ll;          /* offset into the log text */
    size_t have = doff < len ? len - doff : 0;
    if (have > max - k) have = max - k;
    if (!blackbox_read(n, sess, doff, dst + k, have)) have = 0;
    memset(dst + k + have, ' ', max - k - have);
    return max;
}

static void get_bb(usbnic_req_t *r) {
    const char *p = usbnic_req_path(r);       /* /api/bbN.txt */
    uint32_t len, sess, up;
    char line[72];
    if (!(p[7] >= '0' && p[7] <= '7' && strcmp(p + 8, ".txt") == 0)) { json_error(r, 404, "not found"); return; }
    unsigned n = (unsigned)(p[7] - '0');
    if (!blackbox_get(n, &len, &sess, &up)) { json_error(r, 404, "empty slot"); return; }
    usbnic_req_set_ctx(r, BB_CTX(n, sess));
    usbnic_resp_stream(r, 200, "text/plain; charset=utf-8",
                       (uint32_t)bb_line(line, sizeof line, sess, up) + len, fill_bb);
}

/* ---- POST /api/csrf-check, /api/bootsel: the guard has already passed ---- */

static void csrf_end(usbnic_req_t *r, bool complete) {
    if (complete) usbnic_resp_printf(r, 200, "application/json", "{\"ok\":true}");
}

/* No bootloader reboot while a firmware update writes flash or a new image
 * is on trial (it would end the trial: the update would revert). */
const char *usbnic_bootloader_blocked(void) {
    if (fwupd_active()) return "a firmware update is running";
    if (fwupd_on_trial()) return "the new firmware is on trial: wait until it is confirmed";
    return NULL;
}

void usbnic_request_bootloader(void) {
    static const char *logged;              /* a caller may repeat it every pass: log once */
    const char *why = usbnic_bootloader_blocked();
    if (why) {
        if (why != logged) LOG("app: bootloader request ignored: %s", why);
        logged = why;
        return;
    }
    logged = NULL;
    if (!g_bootsel_at_ms) {
        LOG("app: bootloader requested");
        g_bootsel_at_ms = port_time_ms() | 1;     /* 0 means none */
    }
}

static void bootsel_end(usbnic_req_t *r, bool complete) {
    if (!complete) return;
    const char *why = usbnic_bootloader_blocked();
    if (why) {
        LOG("http: bootsel refused: %s", why);
        json_error(r, 409, why);
        return;
    }
    LOG("http: bootsel accepted, rebooting to UF2 bootloader");
    g_bootsel_at_ms = port_time_ms() + 300;
    usbnic_resp_printf(r, 200, "application/json", "{\"ok\":true,\"rebooting\":\"bootsel\"}");
}

static void reset_max_end(usbnic_req_t *r, bool complete) {
    if (!complete) return;
    lwip_stats.mem.max = lwip_stats.mem.used;
    g_stats.txq_max = 0;
    g_stats.loop_max_us = 0;
    g_stats.usb_evt_lat_max_us = 0;
    memset(g_stats.usb_evt_lat_hist, 0, sizeof g_stats.usb_evt_lat_hist);
    memset(g_stats.loop_part_max, 0, sizeof g_stats.loop_part_max);
    g_http_stats.conns_max = g_http_stats.conns;
    ws_reset_max();
    usbnic_resp_printf(r, 200, "application/json", "{\"ok\":true}");
}

/* usb-reconnect: answered first, then off the bus 0.2 s later (the answer
 * is out by then), back 0.5 s after that. The host sees an unplug: the
 * device is unmounted (net state DOWN, which ends jobs, raw TCP connections
 * and the stream), then enumerated again. */
static void usb_back(void *arg) {
    (void)arg;
    LOG("usb: reconnecting (diag)");
    tud_connect();
}

static void usb_off(void *arg) {
    (void)arg;
    tud_disconnect();
    sys_timeout(500, usb_back, NULL);
}

static void usb_reconnect_end(usbnic_req_t *r, bool complete) {
    if (!complete) return;
    const char *why = usbnic_bootloader_blocked();       /* not during an update or a trial */
    if (why) { json_error(r, 409, why); return; }
    LOG("http: usb-reconnect: leaving the bus for 0.5 s");
    sys_timeout(200, usb_off, NULL);
    usbnic_resp_printf(r, 200, "application/json", "{\"ok\":true,\"off_ms\":500}");
}

static const usbnic_post_ops_t reset_max_ops = {NULL, NULL, reset_max_end};
static const usbnic_post_ops_t usb_reconnect_ops = {NULL, NULL, usb_reconnect_end};
static const usbnic_post_ops_t csrf_ops = {NULL, NULL, csrf_end};
static const usbnic_post_ops_t bootsel_ops = {NULL, NULL, bootsel_end};

/* ---- init ---- */

static http_guard_t guard;
extern const usbnic_file_t usbnic_core_files[];      /* core/ui, generated */
extern const unsigned usbnic_core_files_count;

void core_api_init(void) {
    guard = (http_guard_t){
        .ip = g_ids.ip_str, .hostname = g_ids.hostname, .alias = USBNIC_DNS_ALIAS,
        .token_header = USBNIC_TOKEN_HEADER, .token = g_ids.token,
    };
    usbnic_http_core_static(usbnic_core_files, usbnic_core_files_count);
    usbnic_http_get("/api/session", get_session);
    usbnic_http_get("/api/info", get_info);
    usbnic_http_get("/api/log", get_log);
    usbnic_http_get("/api/bb*", get_bb);
    usbnic_http_post("/api/csrf-check", &csrf_ops, 1024);
    usbnic_http_post("/api/bootsel", &bootsel_ops, 1024);
    usbnic_http_post("/api/diag/reset-max", &reset_max_ops, 1024);
    usbnic_http_post("/api/diag/usb-reconnect", &usb_reconnect_ops, 1024);
    ws_init();                                       /* the stream's control and log channels */
    action_api_init();
    fwupd_api_init();
}

void core_api_listen(void) {
    usbnic_http_init(&guard, 80);
    LOG("http: listening on %s:80", g_ids.ip_str);
}
