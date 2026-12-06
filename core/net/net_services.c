/* SPDX-License-Identifier: Apache-2.0 */
#include <stdio.h>
#include <string.h>

#include "lwip/apps/mdns.h"
#include "lwip/ip4_addr.h"
#include "usbnic/port.h"

#include "dhserver.h"
#include "dns_own.h"
#include "logring.h"
#include "net_glue.h"
#include "net_services.h"
#include "rx_hold.h"
#include "tcp_service.h"
#include "usbnic/http.h"
#include "usbnic_config.h"
#include "stats.h"

extern uint8_t tud_network_mac_address[6];

probe_ids_t g_ids;

void probe_ids_init(void) {
    port_unique_id(g_ids.uid);
    for (int i = 0; i < 8; i++) sprintf(&g_ids.uid_str[2 * i], "%02X", g_ids.uid[i]);
    snprintf(g_ids.hostname, sizeof g_ids.hostname, USBNIC_HOSTNAME_PREFIX "-%02x%02x",
             g_ids.uid[6], g_ids.uid[7]);

    /* MACs from the UID. Device (lwIP netif): locally administered 02:...
     * Host side (reported in iMACAddress): the same with the
     * locally-administered bit CLEAR. Linux usbnet names a point-to-point
     * adapter with a local MAC usb%d, otherwise eth%d, and Android 13/14 (and
     * vendor images such as the owner's Android 17 phone) only manage eth\d+
     * interfaces (plan 7.4). This uses OUI space the project does not own,
     * accepted by the owner for this point-to-point link. */
    uint8_t mac[6] = {0x02, g_ids.uid[3], g_ids.uid[4], g_ids.uid[5], g_ids.uid[6],
                      (uint8_t)(g_ids.uid[7] & 0xFE)};
    memcpy(g_ids.mac_dev, mac, 6);
    g_ids.mac_dev[5] ^= 0x01;
    mac[0] = 0x00;
    memcpy(g_ids.mac_host, mac, 6);
    memcpy(tud_network_mac_address, mac, 6);

#if USBNIC_FIXED_IP
    IP4_ADDR((ip4_addr_t *)&g_ids.ip_dev, 192, 168, 7, 1);
    IP4_ADDR((ip4_addr_t *)&g_ids.ip_host, 192, 168, 7, 2);
    IP4_ADDR((ip4_addr_t *)&g_ids.netmask, 255, 255, 255, 0);
#else
    uint8_t b = (uint8_t)(200 + g_ids.uid[6] % 50), c = g_ids.uid[7];
    IP4_ADDR((ip4_addr_t *)&g_ids.ip_dev, 10, b, c, 1);
    IP4_ADDR((ip4_addr_t *)&g_ids.ip_host, 10, b, c, 2);
    IP4_ADDR((ip4_addr_t *)&g_ids.netmask, 255, 255, 255, 252);
#endif
    ip4addr_ntoa_r((ip4_addr_t *)&g_ids.ip_dev, g_ids.ip_str, sizeof g_ids.ip_str);
    ip4addr_ntoa_r((ip4_addr_t *)&g_ids.ip_host, g_ids.host_ip_str, sizeof g_ids.host_ip_str);

    g_ids.nonce = port_random32();
    snprintf(g_ids.nonce_str, sizeof g_ids.nonce_str, "%08lx", (unsigned long)g_ids.nonce);
    for (int i = 0; i < 4; i++)
        snprintf(&g_ids.token[8 * i], 9, "%08lx", (unsigned long)port_random32());

    g_ids.reset_reason = port_reset_reason();
}

/* ---- DHCP: one entry, the host address; a router only for Android ---- */

/* lwIP's IP4 input hook (lwipopts.h) sees each packet before UDP delivery.
 * For DHCP requests to port 67 it logs the vendor class (option 60) and
 * makes the reply carry option 3 (router = device) only when the vendor
 * class starts with "android-dhcp": without a default route Android never
 * uses the link (plan 7.4). Every other client (Windows, Linux) gets no
 * router, so its default route is never touched. dhserver reads
 * dhcp_config.router per packet, right after this hook. */
#include "lwip/prot/ip4.h"
#include "lwip/prot/udp.h"
static dhcp_config_t dhcp_config;
int usbnic_ip4_input_hook(struct pbuf *p, struct netif *inp) {
    (void)inp;
    /* hot path: every received IPv4 packet. Look at three header bytes, no copy. */
    int v = pbuf_try_get_at(p, 0);
    if (v < 0 || (v >> 4) != 4 || pbuf_try_get_at(p, 9) != IP_PROTO_UDP) return 0;
    const u16_t udp = (u16_t)((v & 0x0F) * 4);
    if (pbuf_try_get_at(p, udp + 2) != 0 || pbuf_try_get_at(p, udp + 3) != 67) return 0;
    /* DHCP request: walk the BOOTP message in place (rare, a few per session) */
    const u16_t d = udp + 8;
#define AT(o) pbuf_try_get_at(p, (u16_t)(d + (o)))
    if (AT(236) != 99 || AT(237) != 130 || AT(238) != 83 || AT(239) != 99) return 0;
    char vc[48] = "-";
    int type = 0;
    for (int o = 240, guard = 0; guard < 128; guard++) {
        int code = AT(o);
        if (code < 0 || code == 255) break;
        if (code == 0) { o++; continue; }
        int l = AT(o + 1);
        if (l < 0 || AT(o + 1 + l) < 0) break;              /* truncated option */
        if (code == 53 && l >= 1) type = AT(o + 2);
        if (code == 60) {
            int m = l < (int)sizeof vc - 1 ? l : (int)sizeof vc - 1;
            for (int i = 0; i < m; i++) {
                int ch = AT(o + 2 + i);
                vc[i] = (ch >= 32 && ch < 127) ? (char)ch : '?';
            }
            vc[m] = 0;
        }
        o += 2 + l;
    }
    uint8_t mac[6];
    for (int i = 0; i < 6; i++) mac[i] = (uint8_t)(AT(28 + i) & 0xFF);
#undef AT
    bool android = strncmp(vc, "android-dhcp", 12) == 0;
    dhcp_config.router.addr = android ? g_ids.ip_dev : 0;
    LOG("dhcp: type %d from %02x:%02x:%02x:%02x:%02x:%02x vendor \"%s\"%s", type,
        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], vc, android ? " -> router option" : "");
    return 0;                                       /* never eat the packet */
}

static dhcp_entry_t dhcp_entries[1];
static uint8_t last_lease_mac[6];

static void mdns_txt(struct mdns_service *service, void *userdata) {
    (void)userdata;
    mdns_resp_add_service_txtitem(service, "path=/", 6);
}

void net_services_init(void) {
    dhcp_entries[0].addr.addr = g_ids.ip_host;
    dhcp_entries[0].lease = PROBE_DHCP_LEASE_S;
    dhcp_config.router.addr = 0;            /* option 3: Android only, see the hook */
    dhcp_config.port = 67;
    dhcp_config.dns.addr = g_ids.ip_dev;    /* option 6 = device */
    dhcp_config.domain = "usb";             /* option 15 */
    dhcp_config.num_entry = 1;
    dhcp_config.entries = dhcp_entries;
    if (dhserv_init(&dhcp_config) != ERR_OK) LOG("dhcp: init FAILED");

    if (dns_own_init() != ERR_OK) LOG("dns: init FAILED");

    mdns_resp_init();
    if (mdns_resp_add_netif(&g_netif, g_ids.hostname) != ERR_OK)
        LOG("mdns: add_netif FAILED");
    else if (mdns_resp_add_service(&g_netif, g_ids.hostname, "_http", DNSSD_PROTO_TCP,
                                   80, mdns_txt, NULL) < 0)
        LOG("mdns: add_service FAILED");
    else
        LOG("mdns: %s.local + _http._tcp:80", g_ids.hostname);
}

/* The safety net under rx_hold.h: whatever the cause, a device that cannot
 * receive must not need a power cycle. While no receive buffer could be had
 * for RX_RESCUE_MS on end (each try is a datagram the host sent and NCM
 * offers again), release what connections hold: the raw TCP ones first,
 * HTTP after another RX_RESCUE_MS, and so on in turn. Bursts empty the
 * pool for milliseconds; the host gives up on its own queue after 5 s. */
#define RX_RESCUE_MS 3000

static void rx_rescue(void) {
    static uint32_t step;
    uint32_t ms = net_glue_rx_starved_ms();
    if (!ms) { step = 0; return; }
    if (ms < RX_RESCUE_MS * (step + 1)) return;
    int pool = rx_hold_pool_free();
    bool raw = (step++ & 1) == 0;
    int n = raw ? tcp_services_abort_all("no receive buffer (rescue)")
                : usbnic_http_abort_all("no receive buffer (rescue)");
    g_stats.rx_rescues++;
    LOG("net: no receive buffer for %u ms (pool %d free): %d %s connection(s) aborted",
        (unsigned)ms, pool, n, raw ? "raw TCP" : "HTTP");
}

void net_services_task(void) {
    rx_rescue();
    const uint8_t *mac = dhcp_entries[0].mac;
    if (memcmp(mac, last_lease_mac, 6) != 0) {
        memcpy(last_lease_mac, mac, 6);
        if (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) {
            g_stats.dhcp_leases++;
            g_stats.lease_active = 1;
            LOG("dhcp: lease %s -> %02x:%02x:%02x:%02x:%02x:%02x", g_ids.host_ip_str,
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
            mdns_resp_announce(&g_netif);
        }
    }
}

void net_services_usb_reset(void) {
    memset(dhcp_entries[0].mac, 0, 6);
    memset(last_lease_mac, 0, 6);
    g_stats.lease_active = 0;
}
