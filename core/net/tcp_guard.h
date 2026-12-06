/* SPDX-License-Identifier: Apache-2.0 */
/* Raw TCP services: does a connection start like an HTTP request?
 * A web page can make the browser send a blind cross-origin POST to any
 * port of the device; to a line-based service its body lines would look
 * like commands. So the first bytes of every raw TCP connection are held
 * back until they are known not to be an HTTP request line (docs/
 * architecture.md, "Raw TCP services"). Pure logic: shared by the firmware
 * and the unit tests. */
#ifndef TCP_GUARD_H
#define TCP_GUARD_H

#include <stddef.h>
#include <stdint.h>

/* bytes the decision may need: the longest method plus its space */
#define TCP_PREFIX_MAX 8

typedef enum {
    TCP_PREFIX_MORE = -1,       /* still a prefix of some method: wait for more */
    TCP_PREFIX_OK = 0,          /* not an HTTP request line */
    TCP_PREFIX_HTTP = 1,        /* "<METHOD> ": an HTTP request (or the HTTP/2 preface) */
} tcp_prefix_t;

/* The verdict for the first n bytes of a connection (any n; only the
 * first TCP_PREFIX_MAX matter). Methods are matched case-insensitively. */
tcp_prefix_t tcp_http_prefix(const uint8_t *p, size_t n);

#endif
