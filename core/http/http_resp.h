/* SPDX-License-Identifier: Apache-2.0 */
/* The HTTP response head. Pure logic: shared by the firmware and the unit
 * tests. Built without printf: on the RP2040 the head is written for every
 * request, and printf's code is large and cold in the flash cache. */
#ifndef HTTP_RESP_H
#define HTTP_RESP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Every response: no caching, no MIME sniffing, never framed by another
 * page (clickjacking: X-Frame-Options for old browsers, CSP for new ones). */
#define HTTP_SEC_HEADERS "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n" \
                         "X-Frame-Options: DENY\r\nContent-Security-Policy: frame-ancestors 'none'\r\n"
/* Pages also get a script/style policy: everything from the device itself, no
 * inline script or style. App pages may only talk to the device; /system
 * keeps connect-src open, because its CSRF self-test must send a real
 * cross-origin request to the device's other name. */
#define HTTP_PAGE_CSP(conn) "Content-Security-Policy: default-src 'self'; connect-src " conn "; " \
                            "img-src 'self' data:; base-uri 'none'; form-action 'none'\r\n"
#define HTTP_APP_CSP     HTTP_PAGE_CSP("'self'")
#define HTTP_SYSTEM_CSP  HTTP_PAGE_CSP("*")
#define HTTP_HEAD_500    "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n" HTTP_SEC_HEADERS \
                         "Connection: close\r\n\r\n"

const char *http_reason(int status);

/* Write the head of a response with `len` body bytes into out[0..max):
 *   HTTP/1.1 <status> <reason>, Content-Type, Content-Length, the security
 *   headers, Allow (405 only), the page CSP (text/html only; the /system one
 *   for path /system or /system.html), Connection: keep-alive|close.
 * Returns its length, or 0 if it would not fit in max - 1 bytes (then out
 * holds no usable head: the caller never sends a truncated one). No NUL. */
size_t http_resp_head(char *out, size_t max, int status, const char *ctype, uint32_t len,
                      const char *path, bool keep_alive);

#endif
