/* SPDX-License-Identifier: Apache-2.0 */
/* The WebSocket stream: the core's side (usbnic/ws.h is the apps' side). */
#ifndef WS_SERVER_H
#define WS_SERVER_H

#include <stdbool.h>
#include <stdint.h>

#include "usbnic/json.h"

struct tcp_pcb;
struct pbuf;

#define WS_PATH "/api/ws"

/* from core_api_init(), before the app's init(): the control and log channels */
void ws_init(void);

/* The HTTP server hands over a connection whose handshake passed EVERY
 * check (Host, upgrade, version, key, Origin, token): the 101 is queued on
 * pcb, rx holds any bytes that followed the request. Takes over from the
 * stream that is open now, if any. Called inside lwIP's input path: no app
 * callback runs here. */
void ws_adopt(struct tcp_pcb *pcb, struct pbuf *rx);

/* a handshake that failed (counted; the HTTP server logs it) */
void ws_refused(void);

/* main loop, loop_part_max index 11: input, app callbacks, timers, output */
void ws_task(void);

/* USB link down (unplug, suspend, host driver stops): end the stream */
void ws_net_down(void);

/* every WebSocket connection, now (rescue, firmware update, reboot);
 * returns how many */
int ws_abort_all(const char *why);

void ws_info(json_t *j);
void ws_reset_max(void);

#endif
