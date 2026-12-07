/* SPDX-License-Identifier: Apache-2.0 */
#ifndef STATS_H
#define STATS_H
#include <stdint.h>

typedef struct {
    uint32_t rx_pkts, tx_pkts, tx_drops, rx_drops, pbuf_fail, ipv6_drops;
    uint32_t rx_rescues;    /* receiving failed for RX_RESCUE_MS: connections aborted */
    uint32_t dhcp_leases;         /* total leases given */
    uint8_t  lease_active;        /* host holds a lease right now */
    uint32_t dns_q_total, dns_q_own, dns_q_other;
    uint32_t mdns_rx;            /* UDP frames to port 5353 */
    uint32_t http_reqs;
    uint32_t txq_max, txq_spills;   /* queue peak; frames queued after a 5 ms spin */
    /* loop_part_max: longest time per main-loop step (core/main.c PROF), by
     * index; the steps run in this order:
     * 0 tud_task, 1 usbtrace, 2 net_glue_poll, 3 ncm_profile, 4 lwIP timers,
     * 5 net_services, 6 led, 7 blackbox, 8 app_glue_task (the app's task),
     * 9 tcp_services_flush, 11 ws_task (WebSocket), 10 fwupd_task + watchdog
     * feed. Index 11 runs between 9 and 10: it was added later, and the
     * indices of the older steps do not move (tools read them by index). */
#define LOOP_PARTS 12
    uint32_t loops_per_s, loop_max_us, loop_part_max[LOOP_PARTS];
    /* USB event latency: from the interrupt that queued the oldest pending
     * TinyUSB event to the end of the tud_task() that handled it. Bounds how
     * late a timestamp taken in a class callback is (tapster TIME_TX).
     * Buckets: < 100 us, < 1 ms, < 10 ms, >= 10 ms. */
    uint32_t usb_evt_lat_max_us, usb_evt_lat_hist[4];
    uint32_t csrf_ok, csrf_reject;
    uint32_t usb_mounts;
    uint32_t ncm_req_ok, ncm_req_stall;  /* NCM class requests on EP0 */
    uint8_t  usb_config;         /* active configuration value */
    uint32_t last_http_ms;       /* for LED flicker */
    char     dns_other[8][48];   /* last 8 foreign names, ring */
    uint8_t  dns_other_head;
} probe_stats_t;

extern probe_stats_t g_stats;
void stats_dns_other(const char *name);
/* after every tud_task() call: the USB event latency above (core/main.c) */
void usb_evt_latency(void);

#endif
