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

    /* locally administered unicast MAC from the UID; device = host ^ 1 */
    uint8_t mac[6] = {0x02, g_ids.uid[3], g_ids.uid[4], g_ids.uid[5], g_ids.uid[6],
                      (uint8_t)(g_ids.uid[7] & 0xFE)};
    memcpy(g_ids.mac_host, mac, 6);
    memcpy(tud_network_mac_address, mac, 6);
    memcpy(g_ids.mac_dev, mac, 6);
    g_ids.mac_dev[5] ^= 0x01;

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

/* ---- DHCP: one entry, the host address; never a router ---- */

static dhcp_entry_t dhcp_entries[1];
static dhcp_config_t dhcp_config;
static uint8_t last_lease_mac[6];

static void mdns_txt(struct mdns_service *service, void *userdata) {
    (void)userdata;
    mdns_resp_add_service_txtitem(service, "path=/", 6);
}

void net_services_init(void) {
    dhcp_entries[0].addr.addr = g_ids.ip_host;
    dhcp_entries[0].lease = PROBE_DHCP_LEASE_S;
    dhcp_config.router.addr = 0;            /* option 3 never sent */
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
