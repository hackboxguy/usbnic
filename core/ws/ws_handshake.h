/* SPDX-License-Identifier: Apache-2.0 */
/* WebSocket opening handshake (RFC 6455 section 4): the checks a request
 * must pass before the server answers 101, and the accept key. Pure logic:
 * shared by the firmware and the unit tests.
 *
 * Browsers do not apply CORS to WebSocket, so the handshake itself carries
 * the guard (plan section 6): an allowed Host, an Origin that is PRESENT and
 * names this device (cross-site WebSocket hijacking), and the per-boot
 * token. JS cannot set headers on a WebSocket, so the token travels as a
 * subprotocol: new WebSocket(url, ["usbnic.1", "t." + token]). The server
 * answers with "usbnic.1" only, never with the token. Everything is checked
 * before the upgrade, so a request that fails any check never gets a
 * connection (nor takes the single stream from the page that holds it). */
#ifndef WS_HANDSHAKE_H
#define WS_HANDSHAKE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "http_guard.h"

#define WS_PROTOCOL       "usbnic.1"     /* the subprotocol (and version) answered */
#define WS_TOKEN_PREFIX   "t."           /* the token's subprotocol entry: "t.<token>" */
#define WS_ACCEPT_LEN     28             /* base64 of a SHA-1 */

/* SHA-1 (FIPS 180-1), one shot. Only for the accept key: SHA-1 is not used
 * for anything that needs collision resistance. */
void ws_sha1(const void *data, size_t len, uint8_t out[20]);

/* Standard base64 with padding, NUL-terminated. false (out untouched) if
 * out (outmax bytes, NUL included) is too small. */
bool ws_base64(const uint8_t *in, size_t n, char *out, size_t outmax);

/* A Sec-WebSocket-Key: exactly 24 characters, the canonical base64 of 16
 * bytes (RFC 6455 4.1: "a randomly selected 16-byte value ... base64-encoded"). */
bool ws_key_valid(const char *key);

/* Sec-WebSocket-Accept for a key: base64(SHA-1(key + RFC 6455 GUID)). */
void ws_accept_key(const char *key, char out[WS_ACCEPT_LEN + 1]);

typedef struct {
    int status;                    /* 0: upgrade; else 400, 403 or 426 */
    const char *why;               /* short reason for the log and the error body */
    char accept[WS_ACCEPT_LEN + 1];/* Sec-WebSocket-Accept, when status is 0 */
} ws_hs_t;

/* Check the request's headers hdrs[0..len) (the head after the request
 * line, as http_get_header() takes it) for an upgrade to this device's
 * stream. The caller has already checked the method (GET), HTTP/1.1 and
 * that there is no body. Checked in this order:
 *   Host allowed                                 403 "bad host"
 *   Upgrade: websocket, Connection: ... upgrade  400 "not an upgrade"
 *   Sec-WebSocket-Version: 13                    426 "version" (answer with
 *                                                 Sec-WebSocket-Version: 13)
 *   Sec-WebSocket-Key valid                      400 "bad key"
 *   Origin present                               403 "no origin"
 *   Origin http://<allowed host>, no port, path  403 "bad origin"
 *   Sec-WebSocket-Protocol lists usbnic.1        403 "no protocol"
 *   ... and t.<token>                            403 "no token" / "bad token"
 * A header value too long for its buffer is refused (400 "header too
 * long"), never compared truncated. Only the first line of a header counts. */
void ws_handshake_check(const http_guard_t *g, const char *hdrs, size_t len, ws_hs_t *out);

/* The 101 answer for an accepted handshake: the accept key and the
 * subprotocol "usbnic.1" (never the token). Returns its length, or 0 if
 * out (max bytes) is too small. */
#define WS_101_MAX 192
size_t ws_101(char *out, size_t max, const char *accept);

#endif
