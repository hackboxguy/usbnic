/* SPDX-License-Identifier: Apache-2.0 */
/* Core side of the app API: routes, actions, app callbacks (not for apps). */
#ifndef CORE_API_H
#define CORE_API_H

#include <stdbool.h>
#include <stdint.h>

void core_api_init(void);        /* core routes; before the app's init() */
void core_api_listen(void);      /* after the app's init(): start the server */
void action_api_init(void);
void action_task(void);          /* every main-loop pass, after the app's task() */
void action_abort_job(const char *why);  /* cancel() the running job, end it as failed */

void app_glue_init(void);        /* core routes, app init(), listen */
void app_glue_task(void);        /* app task(), net state, actions */
void app_glue_shutdown(void);    /* before any reboot */
bool usbnic_app_busy(void);

extern uint32_t g_bootsel_at_ms; /* main loop reboots to BOOTSEL then */

#endif
