/* SPDX-License-Identifier: Apache-2.0 */
/* Raw TCP services: the core's side (usbnic/tcp.h is the apps' side). */
#ifndef TCP_SERVICE_H
#define TCP_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

#ifndef USBNIC_TCP_MAX_SERVICES
#define USBNIC_TCP_MAX_SERVICES 2
#endif

typedef struct {
    uint32_t enabled_count;     /* times turned on since boot */
    uint32_t accepted;          /* connections passed to the app */
    uint32_t refused_peer;      /* not the leasing host: reset */
    uint32_t refused_busy;      /* a second connection: reset */
    uint32_t http_rejected;     /* started like an HTTP request: closed */
    uint32_t undecided;         /* no decisive first bytes in time: closed */
    uint32_t silent;            /* no byte at all for 30 s: closed */
    uint32_t replaced;          /* a silent connection gave way to a new one */
    uint32_t close_unsent;      /* a graceful close dropped staged bytes lwIP could not take */
    uint32_t held_refused;      /* a segment refused for now: the input held was at its limit */
    uint32_t rx, tx;            /* bytes passed to / acknowledged from the app's connection */
} tcp_svc_stats_t;

typedef struct {
    const char *name;
    uint16_t port;
    bool on, connected;
    tcp_svc_stats_t st;
} tcp_svc_info_t;

/* the USB link went down: close every connection (services stay on) */
void tcp_services_net_down(void);
int tcp_services_count(void);
void tcp_services_flush(void);
int tcp_services_abort_all(const char *why);   /* every connection, now; returns how many */       /* main loop, after the app's task: send what was queued */
void tcp_service_info(int i, tcp_svc_info_t *out);

#endif
