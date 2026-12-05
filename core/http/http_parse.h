/* SPDX-License-Identifier: Apache-2.0 */
/* HTTP/1.x request-head parser. Pure logic: shared by the firmware and the
 * unit tests. Works on the raw head as received; header values are looked
 * up afterwards with http_get_header() (http_guard.h). */
#ifndef HTTP_PARSE_H
#define HTTP_PARSE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HTTP_PATH_MAX   96
#define HTTP_QUERY_MAX  96

typedef enum { HTTP_M_GET = 1, HTTP_M_POST, HTTP_M_HEAD, HTTP_M_OPTIONS, HTTP_M_OTHER } http_method_t;

typedef struct {
    http_method_t method;
    char     path[HTTP_PATH_MAX];      /* decoded nothing: raw path, no query */
    char     query[HTTP_QUERY_MAX];    /* after '?', may be empty */
    bool     http11;
    bool     keep_alive;               /* HTTP/1.1 default, "Connection: close" clears */
    bool     has_len;                  /* Content-Length present and valid */
    uint32_t content_len;
    bool     chunked;                  /* Transfer-Encoding present (not supported) */
    size_t   head_len;                 /* bytes up to and including the blank line */
} http_head_t;

/* Find the end of the head in buf[0..len). Returns the head length
 * (including the final CRLF CRLF, or LF LF), or 0 if it is not complete. */
size_t http_head_end(const char *buf, size_t len);

/* Parse a complete head (as returned by http_head_end). Returns 0 on success
 * or an HTTP status for the error response: 400 (malformed), 414 (path or
 * query too long), 505 (not HTTP/1.x). */
int http_parse_head(const char *buf, size_t head_len, http_head_t *h);

/* Value of query parameter `name` (no %-decoding; values are numbers here).
 * Returns false if absent. */
/* 1: found, value in out; 0: not present; -1: present but longer than
 * outmax - 1 characters: out is "" (never a truncated value). */
int http_query_param(const char *query, const char *name, char *out, size_t outmax);

#endif
