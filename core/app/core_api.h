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
const char *action_running(uint32_t *job);  /* id of the running action (and its job), or NULL */

/* firmware update (fwupdate.c) */
void fwupd_boot(void);           /* early in main(): finish or report the last update */
void fwupd_api_init(void);
void fwupd_task(void);           /* every main-loop pass: trial window, reboots */
void fwupd_http_request(uint32_t peer);  /* every request that passed the Host check */
bool fwupd_active(void);         /* upload or reboot under way: no new jobs, no recorder writes */
bool fwupd_on_trial(void);       /* the running image is on trial: no bootloader reboot */

void app_glue_init(void);        /* core routes, app init(), listen */
void app_glue_task(void);        /* app task(), net state, actions */
void app_glue_shutdown(void);    /* before any reboot */
bool usbnic_app_busy(void);
uint32_t usbnic_busy_toggles(void);     /* busy periods since boot (busy_log.h) */
bool usbnic_quiet_wanted(void);  /* usbnic_set_quiet_wanted() */

extern uint32_t g_bootsel_at_ms; /* main loop reboots to BOOTSEL then */

#endif
