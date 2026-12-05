/* SPDX-License-Identifier: Apache-2.0 */
#include <stdio.h>
#include <string.h>

#include "hardware/watchdog.h"
#include "lwip/apps/mdns.h"
#include "lwip/ip4_addr.h"
#include "pico/rand.h"
#include "pico/unique_id.h"

#include "dhserver.h"
#include "dns_own.h"
#include "logring.h"
#include "net_glue.h"
#include "net_services.h"
#include "usbnic_config.h"
#include "stats.h"

extern uint8_t tud_network_mac_address[6];

probe_ids_t g_ids;

void probe_ids_init(void) {
    pico_unique_board_id_t id;
    pico_get_unique_board_id(&id);
    memcpy(g_ids.uid, id.id, 8);
    for (int i = 0; i < 8; i++) sprintf(&g_ids.uid_str[2 * i], "%02X", g_ids.uid[i]);
    snprintf(g_ids.hostname, sizeof g_ids.hostname, PROBE_HOSTNAME_PREFIX "-%02x%02x",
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

#if PROBE_FIXED_IP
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

    g_ids.nonce = get_rand_32();
    snprintf(g_ids.nonce_str, sizeof g_ids.nonce_str, "%08lx", (unsigned long)g_ids.nonce);
    for (int i = 0; i < 4; i++)
        snprintf(&g_ids.token[8 * i], 9, "%08lx", (unsigned long)get_rand_32());

    g_ids.reset_reason = watchdog_enable_caused_reboot() ? "watchdog" : "power-on/run";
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
    uint8_t b[600];
    int n = pbuf_copy_partial(p, b, sizeof b, 0);
    if (n < 20 || (b[0] >> 4) != 4 || b[9] != IP_PROTO_UDP) return 0;
    int ihl = (b[0] & 0x0F) * 4;
    if (n < ihl + 8 + 240 || ((b[ihl + 2] << 8) | b[ihl + 3]) != 67) return 0;
    const uint8_t *d = b + ihl + 8;                 /* BOOTP */
    int dl = n - ihl - 8;
    if (d[236] != 99 || d[237] != 130 || d[238] != 83 || d[239] != 99) return 0;
    char vc[48] = "-";
    int type = 0;
    for (int o = 240; o + 1 < dl && d[o] != 255;) {
        if (d[o] == 0) { o++; continue; }
        int l = d[o + 1];
        if (o + 2 + l > dl) break;
        if (d[o] == 53 && l >= 1) type = d[o + 2];
        if (d[o] == 60) {
            int m = l < (int)sizeof vc - 1 ? l : (int)sizeof vc - 1;
            for (int i = 0; i < m; i++) vc[i] = (d[o + 2 + i] >= 32 && d[o + 2 + i] < 127) ? (char)d[o + 2 + i] : '?';
            vc[m] = 0;
        }
        o += 2 + l;
    }
    bool android = strncmp(vc, "android-dhcp", 12) == 0;
    dhcp_config.router.addr = android ? g_ids.ip_dev : 0;
    LOG("dhcp: type %d from %02x:%02x:%02x:%02x:%02x:%02x vendor \"%s\"%s", type,
        d[28], d[29], d[30], d[31], d[32], d[33], vc,
        android ? " -> router option" : "");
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

void net_services_task(void) {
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
