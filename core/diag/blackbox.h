/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BLACKBOX_H
#define BLACKBOX_H
/* Flight recorder: snapshots of the log ring are written to the last 64 KB
 * of flash (4 slots x 16 KB, one slot per boot, rotating), so a session on a
 * PC where the network never came up can be read back later on another PC
 * via /api/bb0.txt (this boot) ... /api/bb3.txt (three boots ago). */
#include <stdbool.h>
#include <stdint.h>
void blackbox_init(void);              /* pick this boot's slot */
void blackbox_task(void);              /* scheduled snapshots */
void blackbox_trigger(uint32_t delay_ms);
/* Pointer/length of the slot written n boots ago (0 = this boot); false if empty. */
bool blackbox_get(unsigned n, const char **data, int *len, uint32_t *session, uint32_t *uptime_ms);
extern uint32_t g_bb_session, g_bb_writes;
#endif
