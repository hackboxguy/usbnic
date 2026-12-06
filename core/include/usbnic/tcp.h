/* SPDX-License-Identifier: Apache-2.0 */
/* Raw TCP services (slcan, XVC, ...): a port the attached PC's tools connect
 * to directly, without HTTP. The HTTP checks (Host, Origin, token) do not
 * exist on a raw socket, so the core limits access instead:
 *   - a service is off after every boot; the app turns it on (from its page,
 *     through a token-guarded action) and off again; nothing is persisted;
 *   - it listens on the USB link only, and only the PC that holds the DHCP
 *     lease may connect (any other peer gets a reset);
 *   - one connection at a time; a second one gets a reset (unless the
 *     first has never sent a byte, below);
 *   - the first bytes are held back until they are known not to start an
 *     HTTP request ("GET ", "POST ", ...). A connection that does is closed
 *     before the app sees a byte: a web page cannot make the browser talk to
 *     the service (a blind cross-origin POST). The app's accept callback runs
 *     only then, so a service cannot speak first. A connection still
 *     undecided 2 s after its first byte is closed. One that sends nothing
 *     is closed after 30 s (python-can waits 2 s after connecting), and
 *     gives way at once when a new connection arrives;
 *   - the app's protocol closes the connection on the first malformed
 *     command and never resynchronises on garbage.
 * The documented level is: while a service is on, any local process on the
 * attached PC can use it.
 *
 * Callbacks run in the main loop (lwIP context), never in an interrupt. */
#ifndef USBNIC_TCP_H
#define USBNIC_TCP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct usbnic_tcp_conn usbnic_tcp_conn_t;

typedef struct {
    /* a connection passed the checks; its first bytes follow in recv */
    void (*accept)(usbnic_tcp_conn_t *c);
    /* data in order; return the bytes consumed. Less than len holds the rest
     * (and the TCP window closes) until usbnic_tcp_recv_resume(). */
    size_t (*recv)(usbnic_tcp_conn_t *c, const void *p, size_t len);
    /* send space came free (after usbnic_tcp_send() accepted less than asked) */
    void (*writable)(usbnic_tcp_conn_t *c);
    /* the connection is gone (why: "closed by the peer", "service off",
     * "USB link down", the app's own reason, ...). c is invalid afterwards. */
    void (*closed)(usbnic_tcp_conn_t *c, const char *why);
} usbnic_tcp_ops_t;

/* Register a service (at init; up to USBNIC_TCP_MAX_SERVICES). It starts
 * off. name is short, for logs and /api/info. Returns its handle, or -1. */
int usbnic_tcp_service(const char *name, uint16_t port, const usbnic_tcp_ops_t *ops);

/* Turn a service on (listen) or off (stop listening, close its connection).
 * false: it could not listen (logged). */
bool usbnic_tcp_enable(int svc, bool on);
bool usbnic_tcp_enabled(int svc);
/* the service's open connection, or NULL */
usbnic_tcp_conn_t *usbnic_tcp_connection(int svc);

/* Queue up to len bytes (copied); returns the bytes accepted, 0 when the
 * send buffer is full (writable() follows) or the heap reserve is reached. */
size_t usbnic_tcp_send(usbnic_tcp_conn_t *c, const void *data, size_t len);
/* bytes usbnic_tcp_send() would accept now */
size_t usbnic_tcp_send_space(usbnic_tcp_conn_t *c);
/* deliver held data again (the app can take more now); call from task() */
void usbnic_tcp_recv_resume(usbnic_tcp_conn_t *c);
/* close the connection (why goes to the log and to closed()) */
void usbnic_tcp_close(usbnic_tcp_conn_t *c, const char *why);

#endif
