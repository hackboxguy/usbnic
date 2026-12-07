/* SPDX-License-Identifier: MIT */
/*
 * netif <-> TinyUSB net class glue.
 * Structure follows TinyUSB examples/device/net_lwip_webserver/src/main.c
 * (MIT, Copyright (c) 2020 Peter Lawrence), adapted: rx is only queued in
 * the USB callback, lwIP input runs from the main loop, tx has a timeout,
 * IPv6 frames are counted and dropped before lwIP.
 */
#include <string.h>

#include "lwip/etharp.h"
#include "lwip/igmp.h"
#include "lwip/init.h"
#include "lwip/pbuf.h"
#include "netif/ethernet.h"
#include "tusb.h"
#include "usbnic/port.h"
#include "class/cdc/cdc.h"
#include "class/net/ncm.h"
#include "class/net/net_device.h"

#include "logring.h"
#include "net_glue.h"
#include "usbnic_config.h"
#include "stats.h"
#include "exp_split.h"

struct netif g_netif;

/* one-slot rx queue: filled by tud_network_recv_cb, drained by net_glue_poll */
static struct pbuf *rx_frame;
/* ECM/RNDIS: one OUT buffer; it must be re-armed (renew) exactly once after
   each frame was accepted. NCM: renew pulls the next datagram from the NTB
   and is safe to call any time. */
static bool rx_need_renew;

/* Non-blocking TX: if the NTB buffers are busy, the frame is queued (pbuf_ref)
 * and sent from net_glue_poll(). The old busy-wait stalled the main loop (no
 * ACK processing) and dropped frames after 50 ms, which cost TCP a ~3 s
 * retransmission timeout. lwIP's TCP will not retransmit a segment whose pbuf
 * is still referenced here, so queueing is safe. */
#define TXQ_LEN 24
static struct pbuf *txq[TXQ_LEN];
static uint8_t txq_head, txq_count;

static void txq_flush(void) {
    while (txq_count) {
        pbuf_free(txq[txq_head]);
        txq_head = (uint8_t)((txq_head + 1) % TXQ_LEN);
        txq_count--;
        g_stats.tx_drops++;
    }
}

static void txq_drain(void) {
    if (!tud_ready()) { txq_flush(); return; }
    while (txq_count) {
        struct pbuf *p = txq[txq_head];
        if (!tud_network_can_xmit(p->tot_len)) return;
        tud_network_xmit(p, 0);
        pbuf_free(p);
        g_stats.tx_pkts++;
        txq_head = (uint8_t)((txq_head + 1) % TXQ_LEN);
        txq_count--;
    }
}

static err_t linkoutput_fn(struct netif *netif, struct pbuf *p) {
    (void)netif;
    if (!tud_ready()) {
        g_stats.tx_drops++;
        return ERR_USE;
    }
    /* Measured (Linux host, 2 MB download): spinning in tud_task() while the
     * NTBs are busy gives 500 KB/s; returning to the main loop and draining
     * the queue from there gives only 290 KB/s, as bulk-IN packets then
     * trickle at ~5/ms instead of ~8.6/ms. So spin briefly first, and queue
     * (never drop) if the host still isn't reading after 5 ms.
     * The spin also drains queued frames first (order is kept). Spinning only
     * while the queue was empty made one 5 ms hiccup permanent: every later
     * frame of a long download went through the queue at 290 KB/s, because
     * TCP kept it from ever emptying (phase 2: one /api/info poll per second
     * during a download was enough). */
    uint32_t t0 = port_time_us();
    XS_ADD(link_n, 1);
    for (;;) {
        txq_drain();
        if (txq_count == 0 && tud_network_can_xmit(p->tot_len)) {
            tud_network_xmit(p, 0);
            g_stats.tx_pkts++;
            XS_ADD(link_us, port_time_us() - t0);
            XS_MAX(link_max_us, port_time_us() - t0);
            return ERR_OK;
        }
        if (port_time_us() - t0 >= 5000) break;
        XS_ADD(link_spins, 1);
        tud_task();
        usb_evt_latency();      /* the events it handled no longer wait for part 0 */
    }
    XS_ADD(link_us, port_time_us() - t0);
    XS_MAX(link_max_us, port_time_us() - t0);
    XS_ADD(link_queued, 1);
    g_stats.txq_spills++;
    if (txq_count == TXQ_LEN) {
        g_stats.tx_drops++;
        return ERR_MEM;
    }
    pbuf_ref(p);
    txq[(txq_head + txq_count) % TXQ_LEN] = p;
    txq_count++;
    if (txq_count > g_stats.txq_max) g_stats.txq_max = txq_count;
    return ERR_OK;
}

static err_t netif_init_cb(struct netif *netif) {
    netif->mtu = CFG_TUD_NET_MTU - 14;   /* 1514 frame - ethernet header */
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_LINK_UP |
                   NETIF_FLAG_UP | NETIF_FLAG_IGMP;
    netif->name[0] = 'u';
    netif->name[1] = 's';
    netif->linkoutput = linkoutput_fn;
    netif->output = etharp_output;
    netif->hostname = g_ids.hostname;
    return ERR_OK;
}

void net_glue_init(void) {
    ip4_addr_t ip, mask, gw;
    ip.addr = g_ids.ip_dev;
    mask.addr = g_ids.netmask;
    ip4_addr_set_zero(&gw);

    g_netif.hwaddr_len = 6;
    memcpy(g_netif.hwaddr, g_ids.mac_dev, 6);
    netif_add(&g_netif, &ip, &mask, &gw, NULL, netif_init_cb, ethernet_input);
    netif_set_default(&g_netif);
    netif_set_up(&g_netif);
}

/* when receiving started to fail for want of a pool buffer (0: it does
 * not); NCM offers the same datagram again on every renew, so any success
 * clears it */
static uint32_t rx_starved_at;

uint32_t net_glue_rx_starved_ms(void) {
    return rx_starved_at ? port_time_ms() - rx_starved_at : 0;
}

bool tud_network_recv_cb(const uint8_t *src, uint16_t size) {
    if (rx_frame) return false;          /* still busy: NCM retries on renew */
    rx_need_renew = true;
    if (size < 14) return true;          /* runt: consume and ignore */
    g_stats.rx_pkts++;

    uint16_t ethertype = (uint16_t)((src[12] << 8) | src[13]);
    if (ethertype == 0x86DD) {           /* IPv6: disabled, count and drop */
        g_stats.ipv6_drops++;
        return true;
    }
    if (ethertype == 0x0800 && size >= 14 + 20 + 8 && src[14 + 9] == 17) {
        unsigned ihl = (src[14] & 0x0F) * 4u;
        if (size >= 14 + ihl + 4 && ((src[14 + ihl + 2] << 8) | src[14 + ihl + 3]) == 5353)
            g_stats.mdns_rx++;
    }
    struct pbuf *p = pbuf_alloc(PBUF_RAW, size, PBUF_POOL);
    if (!p) {
        g_stats.pbuf_fail++;
        if (!rx_starved_at) { rx_starved_at = port_time_ms(); if (!rx_starved_at) rx_starved_at = 1; }
        rx_need_renew = false;           /* NCM retries later; ECM/RNDIS re-arms itself */
        return false;
    }
    rx_starved_at = 0;
    pbuf_take(p, src, size);
    rx_frame = p;
    return true;
}

uint16_t tud_network_xmit_cb(uint8_t *dst, void *ref, uint16_t arg) {
    (void)arg;
    struct pbuf *p = (struct pbuf *)ref;
    return pbuf_copy_partial(p, dst, p->tot_len, 0);
}

void tud_network_init_cb(void) {
    if (rx_frame) {
        pbuf_free(rx_frame);
        rx_frame = NULL;
    }
    rx_need_renew = false;
}

void net_glue_poll(void) {
    XS_PASS_BEGIN();
    txq_drain();
    /* renew pulls the next datagram out of the NTB synchronously, so this
       drains up to 8 frames per main-loop pass */
    for (int i = 0; i < 8; i++) {
        if (rx_frame) {
            struct pbuf *p = rx_frame;
            rx_frame = NULL;
            XS_ADD(frames, 1);
            if (g_netif.input(p, &g_netif) != ERR_OK) pbuf_free(p);
        }
        rx_need_renew = false;
        tud_network_recv_renew();
        if (!rx_frame) break;
    }
    XS_PASS_END();
}

int probe_ncm_profile_count(void);
const char *probe_ncm_set_profile(int i);

int g_ncm_profile;
const char *g_ncm_profile_name = "";
static uint32_t ntbp_at_ms;          /* GetNtbParameters answered, waiting for alt 1 */
static bool ntbp_waiting;
static uint32_t reconnect_at_ms;     /* tud_connect() due */

void ncm_profile_init(void) {
    g_ncm_profile_name = probe_ncm_set_profile(0);
    LOG("ncm: profile %s", g_ncm_profile_name);
}

/* Windows UsbNcm selects data alt 1 right after GetNtbParameters if it likes
 * the parameter block. If it doesn't within 2.5 s, re-enumerate with the
 * next profile. */
void ncm_profile_task(void) {
    uint32_t now = port_time_ms();
    if (reconnect_at_ms && (int32_t)(now - reconnect_at_ms) >= 0) {
        reconnect_at_ms = 0;
        LOG("ncm: reconnecting with profile %s", g_ncm_profile_name);
        tud_connect();
    }
    if (ntbp_waiting && now - ntbp_at_ms > 2500) {
        ntbp_waiting = false;
        if (g_ncm_profile + 1 >= probe_ncm_profile_count()) {
            LOG("ncm: profile %s REJECTED (no SetInterface alt 1); all profiles tried",
                g_ncm_profile_name);
            return;
        }
        LOG("ncm: profile %s REJECTED (no SetInterface alt 1 after GetNtbParameters)",
            g_ncm_profile_name);
        g_ncm_profile++;
        g_ncm_profile_name = probe_ncm_set_profile(g_ncm_profile);
        tud_disconnect();
        reconnect_at_ms = now + 500;
    }
}

/* Called by the patched NCM driver for every class request on EP0. */
void probe_ncm_req_cb(uint8_t req, uint16_t wValue, uint16_t wLength, bool ok) {
    static const struct { uint8_t r; const char *n; } names[] = {
        {0x40, "SetEthMulticastFilters"}, {0x41, "SetEthPowerMgmtFilter"},
        {0x42, "GetEthPowerMgmtFilter"}, {0x43, "SetEthPacketFilter"},
        {0x44, "GetEthStatistic"}, {0x80, "GetNtbParameters"}, {0x81, "GetNetAddress"},
        {0x82, "SetNetAddress"}, {0x83, "GetNtbFormat"}, {0x84, "SetNtbFormat"},
        {0x85, "GetNtbInputSize"}, {0x86, "SetNtbInputSize"}, {0x87, "GetMaxDatagramSize"},
        {0x88, "SetMaxDatagramSize"}, {0x89, "GetCrcMode"}, {0x8A, "SetCrcMode"},
        {0xF6, "NtbInputSize applied"}, {0xF1, "SetInterface(data alt)"},
        {0xF2, "RX NTB failed validation, bytes"}, {0xF3, "notify ConnectionSpeedChange"},
        {0xF4, "notify NetworkConnection"}};
    const char *n = "?";
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++)
        if (names[i].r == req) n = names[i].n;
    if (req < 0xF0) { if (ok) g_stats.ncm_req_ok++; else g_stats.ncm_req_stall++; }
    if (req == 0x80) {
        ntbp_at_ms = port_time_ms();
        ntbp_waiting = true;
    } else if (req == 0xF1 && wValue == 1 && ntbp_waiting) {
        ntbp_waiting = false;
        LOG("ncm: profile %s ACCEPTED (host selected data alt 1)", g_ncm_profile_name);
    }
    LOG("ncm: %s (0x%02x) wValue=0x%04x wLength=%u -> %s", n, req, wValue, wLength,
        ok ? "ok" : "STALL");
}
