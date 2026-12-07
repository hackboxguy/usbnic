/* SPDX-License-Identifier: Apache-2.0 */
/* Request header lookup and the state-changing-request guard:
 * token AND Host AND (Origin absent or http://<allowed host>).
 * Pure logic: shared by the firmware and the unit tests. */
#ifndef HTTP_GUARD_H
#define HTTP_GUARD_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    const char *ip;            /* "10.218.234.1" */
    const char *hostname;      /* "<prefix>-xxxx": allows .local and .usb */
    const char *alias;         /* e.g. "probe.usb" (<app>.usb) */
    const char *token_header;  /* "X-Usbnic-Token" */
    const char *token;         /* per-boot token */
} http_guard_t;

/* Copy the value of header `name` (case-insensitive, leading spaces
 * stripped, truncated to outmax-1) from the raw request hdrs[0..len).
 * Scanning stops at a NUL. Returns false if the header is absent. */
bool http_get_header(const char *hdrs, size_t len, const char *name, char *out, size_t outmax);

/* a[0..n) equals b[0..n), ASCII letters compared case-insensitively */
bool http_ci_eq(const char *a, const char *b, size_t n);

/* h is a Host value (optional :port, any case) naming this device. */
bool http_host_allowed(const http_guard_t *g, const char *h);

/* The verdict for a state-changing request; why gets a short reason
 * ("ok", "no token", "bad token", "bad host", "bad origin"). */
bool http_csrf_verdict(const http_guard_t *g, const char *hdrs, size_t len,
                       char *why, size_t whymax);

#endif
