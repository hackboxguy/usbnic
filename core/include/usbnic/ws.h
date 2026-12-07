/* SPDX-License-Identifier: Apache-2.0 */
/* Streaming to the page over one WebSocket (plan section 5.1, phase 3).
 *
 * The page opens ONE WebSocket, GET /api/ws, guarded like a POST and more:
 * an allowed Host, an Origin that is present and names this device, and the
 * per-boot token as a subprotocol:
 *     new WebSocket("ws://" + location.host + "/api/ws", ["usbnic.1", "t." + token])
 * A newer connection that passes every check takes over from the older one,
 * which is closed with code 4000 ("taken over"): one stream per device, and
 * a reloaded page gets it back at once.
 *
 * Inside the connection, named channels. Every message, both ways, starts
 * with one byte, the channel's tag: '0' + its number. '0' is the core's
 * control channel (JSON text); the core's "log" channel is '1'; the app's
 * channels follow in the order registered. Nothing flows on a channel until
 * the page subscribes: it sends '0{"sub":"<name>"}' ('0{"unsub":"<name>"}'
 * to stop), the core answers '0{"sub":"<name>","ok":true}' (or false with a
 * "why"). On open the core sends '0{"hello":1,"api":N,"channels":[...]}'.
 * Text frames from the page may only carry bytes 0x20..0x7e; the core's
 * log channel is sent as binary (the log may hold any byte).
 *
 * All callbacks run from the core's WebSocket step of the main loop
 * (loop_part_max index 11), never inside lwIP's input path, never in an
 * interrupt. usbnic_ws_* may be called from task() and from the callbacks.
 */
#ifndef USBNIC_WS_H
#define USBNIC_WS_H

#include <stdbool.h>
#include <stddef.h>

#define USBNIC_WS_MAX_CHANNELS 8       /* the control channel and the core's log included */
#define USBNIC_WS_MSG_MAX      2048    /* longest message usbnic_ws_send() takes, tag excluded */
#define USBNIC_WS_RX_MAX       255     /* longest message from the page, tag excluded */

typedef struct {
    /* the page subscribed to the channel */
    void (*subscribed)(int ch);
    /* a message from the page on this channel (only while subscribed);
     * text: bytes 0x20..0x7e only. p is valid during the call. */
    void (*message)(int ch, bool text, const void *p, size_t len);
    /* after a refused send: space came free */
    void (*writable)(int ch);
    /* the page unsubscribed, or the stream ended (closed, taken over by
     * another page, USB link down). why: short text for logs. */
    void (*unsubscribed)(int ch, const char *why);
} usbnic_ws_ops_t;

/* Register a channel from init(). name: [a-z0-9._-], at most 23 chars.
 * Returns its number (the tag is '0' + number), or -1 if the table is full. */
int usbnic_ws_channel(const char *name, const usbnic_ws_ops_t *ops);

bool usbnic_ws_subscribed(int ch);

/* The longest message usbnic_ws_send() would take now (0: not subscribed,
 * or no room until writable()). */
size_t usbnic_ws_space(int ch);

/* Send one message, whole or not at all: returns len, or 0 (not subscribed,
 * longer than USBNIC_WS_MSG_MAX, or no room: writable() follows). The data
 * is copied. The app decides whether to drop or retry. */
size_t usbnic_ws_send(int ch, const void *data, size_t len);
/* The same as a text frame: s must be valid UTF-8 (ASCII is). */
size_t usbnic_ws_send_text(int ch, const char *s, size_t len);

#endif
