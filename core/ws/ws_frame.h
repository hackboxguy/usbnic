/* SPDX-License-Identifier: Apache-2.0 */
/* WebSocket frames (RFC 6455 section 5): an incremental parser for what the
 * page sends and the header the server puts in front of what it sends.
 * Pure logic: shared by the firmware and the unit tests.
 *
 * The server's side of the protocol is deliberately small:
 *  - client frames must be masked; server frames never are;
 *  - no extensions: any RSV bit set is a protocol error;
 *  - client data messages are short commands (ASCII JSON, small binary):
 *    at most WS_RX_MAX bytes and never fragmented (browsers do not
 *    fragment messages this small); a longer or fragmented one is refused;
 *  - client text may contain only bytes 0x20..0x7e (the core expects ASCII
 *    JSON); anything else is refused (1007). No UTF-8 validator;
 *  - control frames: FIN set, at most 125 bytes; a close carries no code or
 *    a valid one;
 *  - lengths must use the minimal encoding.
 * The first violation ends the parser: it returns the same close code for
 * every later byte and never resynchronises. */
#ifndef WS_FRAME_H
#define WS_FRAME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WS_RX_MAX       256        /* longest client data message */
#define WS_CTRL_MAX     125        /* longest control payload (RFC 6455 5.5) */
#define WS_HEAD_MAX     10         /* longest server frame header (64-bit length) */

enum {
    WS_OP_CONT = 0x0, WS_OP_TEXT = 0x1, WS_OP_BIN = 0x2,
    WS_OP_CLOSE = 0x8, WS_OP_PING = 0x9, WS_OP_PONG = 0xA,
};

/* close codes (RFC 6455 7.4.1) used by the server */
enum {
    WS_CLOSE_NORMAL = 1000, WS_CLOSE_GOING_AWAY = 1001, WS_CLOSE_PROTOCOL = 1002,
    WS_CLOSE_NO_STATUS = 1005,     /* a close frame without a code (never sent) */
    WS_CLOSE_BAD_DATA = 1007, WS_CLOSE_TOO_BIG = 1009,
    WS_CLOSE_TAKEN_OVER = 4000,    /* usbnic: another page took the stream */
};

typedef struct {
    uint8_t  hdr[14];              /* header bytes so far */
    uint8_t  hlen, hneed;          /* have / need (2 until the length form is known) */
    uint8_t  op;
    uint32_t plen, got;            /* payload length, bytes of it so far */
    uint16_t err;                  /* close code of the violation, 0 while fine */
    uint8_t  msg[WS_RX_MAX];       /* the unmasked payload */
} ws_rx_t;

typedef struct {
    uint8_t        op;             /* WS_OP_TEXT, _BIN, _CLOSE, _PING, _PONG */
    const uint8_t *data;           /* payload (inside the parser: valid until the next feed) */
    size_t         len;
    uint16_t       close_code;     /* WS_OP_CLOSE: its code, WS_CLOSE_NO_STATUS if none */
} ws_msg_t;

typedef enum {
    WS_RX_MORE,                    /* all input taken, no message complete yet */
    WS_RX_MSG,                     /* *msg is a complete message */
    WS_RX_ERR,                     /* protocol violation: close with *code */
} ws_rx_result_t;

void ws_rx_init(ws_rx_t *r);

/* Feed received bytes. *used gets the bytes taken: all of them for MORE,
 * up to the end of the message for MSG (feed the rest again), and for ERR
 * whatever was taken (the rest must be discarded). */
ws_rx_result_t ws_rx_feed(ws_rx_t *r, const uint8_t *p, size_t n, size_t *used,
                          ws_msg_t *msg, uint16_t *code);

/* A server frame header (FIN set, not masked) for a payload of len bytes:
 * returns its length, 2, 4 or 10. */
size_t ws_frame_head(uint8_t out[WS_HEAD_MAX], uint8_t op, uint64_t len);

/* A close code the server accepts from the client (RFC 6455 7.4). */
bool ws_close_code_valid(uint16_t code);

#endif
