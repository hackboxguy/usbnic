/* SPDX-License-Identifier: Apache-2.0 */
/* Own-name DNS server on UDP 53: answers the device's own names, REFUSED
 * for everything else. Never forwards, never recurses. */
#include <string.h>

#include "lwip/pbuf.h"
#include "lwip/udp.h"

#include "dns_own.h"
#include "dns_parse.h"
#include "logring.h"
#include "usbnic_config.h"
#include "stats.h"

#define DNS_PORT     53

static struct udp_pcb *dns_pcb;

static void dns_recv(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                     const ip_addr_t *addr, u16_t port) {
    (void)arg;
    uint8_t msg[DNS_MAX_MSG + 16];
    int len = pbuf_copy_partial(p, msg, DNS_MAX_MSG, 0);
    pbuf_free(p);

    static dns_query_t q;
    if (!dns_parse_query(msg, len, &q)) return;
    g_stats.dns_q_total++;

    uint8_t rcode;
    int ancount = 0;
    if (q.qend < 0) {
        rcode = DNS_RCODE_FORMERR;
        LOG("dns: malformed query from %s", ipaddr_ntoa(addr));
    } else if (dns_is_own_name(q.name, g_ids.hostname, USBNIC_DNS_ALIAS)) {
        g_stats.dns_q_own++;
        rcode = DNS_RCODE_OK;
        if (q.qtype == DNS_T_A && q.qclass == DNS_C_IN) ancount = 1;   /* else NODATA */
        LOG("dns: %s type %u -> %s", q.name, q.qtype, ancount ? g_ids.ip_str : "nodata");
    } else {
        g_stats.dns_q_other++;
        stats_dns_other(q.name);
        /* REFUSED, not NXDOMAIN: "ask another server" rather than "this name
         * does not exist", so Windows falls through to the real (VPN/LAN) DNS
         * and never caches a negative answer from us. */
        rcode = DNS_RCODE_REFUSED;
        LOG("dns: %s type %u -> REFUSED", q.name, q.qtype);
    }

    int n = dns_build_reply(msg, &q, rcode, ancount, (const uint8_t *)&g_ids.ip_dev);
    struct pbuf *r = pbuf_alloc(PBUF_TRANSPORT, (u16_t)n, PBUF_RAM);
    if (!r) return;
    pbuf_take(r, msg, (u16_t)n);
    udp_sendto(pcb, r, addr, port);
    pbuf_free(r);
}

err_t dns_own_init(void) {
    dns_pcb = udp_new();
    if (!dns_pcb) return ERR_MEM;
    err_t e = udp_bind(dns_pcb, IP_ANY_TYPE, DNS_PORT);
    if (e != ERR_OK) return e;
    udp_recv(dns_pcb, dns_recv, NULL);
    return ERR_OK;
}
