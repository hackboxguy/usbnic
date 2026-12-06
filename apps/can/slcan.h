/* SPDX-License-Identifier: Apache-2.0 */
/* slcan (Lawicel ASCII) over TCP: line splitting, command parsing and frame
 * formatting. Pure logic: shared by the firmware and the unit tests.
 *
 * Commands end with CR (a LF right after a CR is ignored). Supported:
 *   ""                 nothing (python-can sends an empty data-bitrate code): CR
 *   Sn                 bit rate, n = 0..8: 10k 20k 50k 100k 125k 250k 500k 800k 1M
 *   O / L / C          open (normal) / open listen-only / close
 *   tiiildd.. / Tiiiiiiiildd..   send a standard / extended frame: "z" / "Z" + CR
 *   riiil / Riiiiiiiil send a remote frame
 *   V / N              version "V0101" / serial "Nxxxx" + CR
 *   F                  status flags "Fxx" + CR (clears them)
 *   Zn                 receive timestamps off (0) / on (1): 4 hex digits,
 *                      milliseconds 0..59999, after the data
 * A well-formed command that cannot run now (O when open, t when closed or
 * listen-only, S when open, a full TX queue) or that is not supported
 * (s, P, A, X, W, M, m, U, Q, CAN FD) answers BEL. Anything else
 * (unknown letter, bad hex, wrong length, an identifier or DLC out of
 * range, a line longer than any command) is malformed: the app closes the
 * connection and never resynchronises on garbage. */
#ifndef SLCAN_H
#define SLCAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "can_frame.h"

#define SLCAN_LINE_MAX 32               /* longest command (T + 8 + 1 + 16 = 26) with room */
#define SLCAN_FRAME_MAX 32              /* longest output line: T + 8 + 1 + 16 + 4 + CR = 31 */

typedef enum {
    SLC_EMPTY, SLC_BITRATE, SLC_OPEN, SLC_LISTEN, SLC_CLOSE, SLC_TX, SLC_VERSION, SLC_SERIAL,
    SLC_STATUS, SLC_TIMESTAMP, SLC_UNSUPPORTED, SLC_BAD,
} slcan_kind_t;

typedef struct {
    slcan_kind_t kind;
    uint32_t bitrate;                   /* SLC_BITRATE */
    bool on;                            /* SLC_TIMESTAMP */
    can_frame_t frame;                  /* SLC_TX */
} slcan_cmd_t;

typedef struct {
    char buf[SLCAN_LINE_MAX];
    uint8_t n;
    bool after_cr;
} slcan_lines_t;

/* Take bytes from p[0..len) up to and including the first CR. *used gets
 * the bytes taken. 1: a line is complete (line, *n; valid until the next
 * call), 0: all taken, no CR yet, -1: the line is longer than any command. */
int slcan_feed(slcan_lines_t *l, const uint8_t *p, size_t len, size_t *used, const char **line, size_t *n);

void slcan_parse(const char *s, size_t n, slcan_cmd_t *c);

/* the receive line for f (with a millisecond timestamp when ts), CR
 * included; returns its length (<= SLCAN_FRAME_MAX) */
size_t slcan_format(const can_frame_t *f, bool ts, char *out);

/* the bit rate of Sn, or 0 */
uint32_t slcan_bitrate(unsigned n);

#endif
