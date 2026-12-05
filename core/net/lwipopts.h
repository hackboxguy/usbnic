/* SPDX-License-Identifier: Apache-2.0 */
#ifndef LWIPOPTS_H
#define LWIPOPTS_H

#define NO_SYS                       1
#define LWIP_SOCKET                  0
#define LWIP_NETCONN                 0
#define SYS_LIGHTWEIGHT_PROT         0
#define MEM_LIBC_MALLOC              0
#define MEM_ALIGNMENT                4
#define MEM_SIZE                     (32 * 1024)
#define MEMP_NUM_TCP_SEG             32
#define MEMP_NUM_TCP_PCB             8
#define MEMP_NUM_TCP_PCB_LISTEN      2
#define MEMP_NUM_UDP_PCB             6
#define MEMP_NUM_SYS_TIMEOUT         (LWIP_NUM_SYS_TIMEOUT_INTERNAL + 8)
#define PBUF_POOL_SIZE               16
#define LWIP_ARP                     1
#define LWIP_ETHERNET                1
#define LWIP_ICMP                    1
#define LWIP_RAW                     0
#define LWIP_UDP                     1
#define LWIP_TCP                     1
#define LWIP_IPV4                    1
#define LWIP_IPV6                    0
#define LWIP_DHCP                    0
#define LWIP_DNS                     0
#define LWIP_IGMP                    1
#define LWIP_SINGLE_NETIF            1
#define LWIP_NETIF_HOSTNAME          1
#define LWIP_NUM_NETIF_CLIENT_DATA   1
#define ETH_PAD_SIZE                 0
#define TCP_MSS                      1460
#define TCP_WND                      (4 * TCP_MSS)
#define TCP_SND_BUF                  (8 * TCP_MSS)
#define TCP_SND_QUEUELEN             ((4 * TCP_SND_BUF) / TCP_MSS)
#define LWIP_TCP_KEEPALIVE           0
/* DHCP server listens on 67 before the host has an address */
#define LWIP_IP_ACCEPT_UDP_PORT(p)   ((p) == PP_NTOHS(67))
#define LWIP_CHKSUM_ALGORITHM        3
#define LWIP_STATS                   1
#define LWIP_STATS_DISPLAY           0
#define MEM_STATS                    1
#define LWIP_DEBUG                   0

/* mDNS */
#define LWIP_MDNS_RESPONDER          1
#define MDNS_MAX_SERVICES            1
#define LWIP_MDNS_SEARCH             0

/* httpd */
#define LWIP_HTTPD_SSI               1
#define LWIP_HTTPD_SSI_INCLUDE_TAG   0
#define LWIP_HTTPD_SSI_MULTIPART     0
#define LWIP_HTTPD_MAX_TAG_INSERT_LEN 64
#define LWIP_HTTPD_CGI               1   /* only for ?kb= on /api/source */
#define LWIP_HTTPD_SUPPORT_POST      1
#define LWIP_HTTPD_POST_MANUAL_WND   1   /* /api/sink throttles the TCP window */
#define LWIP_HTTPD_DYNAMIC_HEADERS   1
#define LWIP_HTTPD_CUSTOM_FILES      1
#define LWIP_HTTPD_DYNAMIC_FILE_READ 1   /* /api/source is generated on the fly */
#define HTTPD_FSDATA_FILE            "pico_fsdata.inc"
#define HTTPD_SERVER_AGENT           "usbnic-probe"

#endif
