/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BLACKBOX_H
#define BLACKBOX_H
/* Flight recorder: snapshots of the log ring are written to the port's
 * recorder slots (usbnic/port.h; rp2: 4 x 16 KB at the end of flash), one
 * slot per boot, rotating, so a session on a PC where the network never came
 * up can be read back later on another PC via /api/bb0.txt (this boot) ...
 * /api/bbN.txt (N boots ago). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
void blackbox_init(void);              /* pick this boot's slot */
void blackbox_task(void);              /* scheduled snapshots */
void blackbox_trigger(uint32_t delay_ms);
void blackbox_snapshot_now(void);      /* before a reboot: the log so far, now */
unsigned blackbox_slots(void);
/* Snapshot written n boots ago (0 = this boot): false if none. */
bool blackbox_get(unsigned n, uint32_t *len, uint32_t *session, uint32_t *uptime_ms);
/* Copy log text of that snapshot from offset off; false if the slot no
 * longer holds boot session `session` or the range is outside the text. */
bool blackbox_read(unsigned n, uint32_t session, uint32_t off, void *buf, size_t len);
extern uint32_t g_bb_session, g_bb_writes;
#include "quiet_gate.h"
extern quiet_gate_t g_quiet;           /* the soft hold-off (usbnic_set_quiet_wanted) */
#endif
