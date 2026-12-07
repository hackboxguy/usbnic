/* SPDX-License-Identifier: Apache-2.0 */
/* usbnic app API (plan section 5.1).
 *
 * One app per image. The app defines `const usbnic_app_t usbnic_app` and the
 * core calls it; everything the app registers (routes, actions) is done from
 * init(). Identity that the host sees (USB product string, hostname prefix,
 * <app>.usb alias) is compile-time and derived from the app name in
 * core/usbnic_config.h; the app's app_config.h may override it.
 *
 * Threading: everything here runs in the single main loop (plan 5.5). No
 * function in this header may be called from an interrupt handler.
 */
#ifndef USBNIC_APP_H
#define USBNIC_APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "usbnic/http.h"
#include "usbnic/json.h"
#include "usbnic/usb.h"
#include "usbnic/ws.h"

/* Version of the HTTP API in this header (/api/session, /api/info, /api/actions,
 * /api/action/<id>, /api/job). Bumped on incompatible changes; clients (the
 * page, scripts, a companion app) read "api" from /api/session or /api/info. */
#define USBNIC_API_VERSION 1

/* ------------------------------------------------------------------ app */

typedef enum {
    USBNIC_NET_DOWN,          /* unplugged, unconfigured or suspended */
    USBNIC_NET_USB_MOUNTED,   /* configured by the host */
    USBNIC_NET_LINK_UP,       /* host selected the NCM data interface (alt 1) */
    USBNIC_NET_LEASED,        /* host holds its DHCP lease: the page is reachable */
} usbnic_net_state_t;

/* USB bus events, for apps that own a USB function (usbnic/usb.h). Called
 * from the main loop (TinyUSB's device task), in the order they happen. */
typedef enum {
    USBNIC_USB_MOUNTED,       /* configured by the host */
    USBNIC_USB_UNMOUNTED,     /* unplugged, bus reset or deconfigured */
    USBNIC_USB_SUSPENDED,     /* bus suspended (host asleep, selective suspend) */
    USBNIC_USB_RESUMED,
} usbnic_usb_event_t;

typedef struct {
    const char *name;                       /* "probe": /api/info "app.name" */
    /* First thing after reset, before the core's own start-up (LED self-test,
     * USB, network): put pins that drive hardware in their safe state. Only
     * port GPIO calls here; nothing else is up yet. */
    void (*early_init)(void);
    void (*init)(void);                     /* after the core is up: register routes, actions */
    void (*task)(void);                     /* every main-loop pass; must not block > ~1 ms */
    void (*on_net)(usbnic_net_state_t s);   /* on every change of state */
    void (*shutdown)(void);                 /* before any reboot: leave pins and buses safe */
    void (*info_json)(json_t *j);           /* app fields inside "app":{...} of /api/info */
    /* USB functions after the network function, NULL-terminated, or NULL
     * for none (usbnic/usb.h). Read once at boot, before USB starts. */
    const usbnic_usb_function_t *const *usb_functions;
    void (*on_usb)(usbnic_usb_event_t e);   /* USB bus events (above) */
    /* Watchdog timeout in ms, 0 = the core's default (2000). An app that
     * drives hardware which must not stay on if the loop hangs sets it
     * shorter; the longest main-loop pass (a flight-recorder write, /api/info
     * loop_max_us) is ~160 ms, so not below ~500. */
    uint16_t watchdog_ms;
    /* Asked just before the cap of usbnic_set_quiet_wanted() lets a held
     * flight-recorder write through: true if interrupts may go off for one
     * flash erase now (nothing driven, no edge due). NULL = any moment. */
    bool (*quiet_break_ok)(void);
} usbnic_app_t;                             /* any callback/pointer may be NULL */

extern const usbnic_app_t usbnic_app;      /* defined by the app */

usbnic_net_state_t usbnic_net_state(void);

/* The app is doing time-critical work: while busy, the core writes no flash
 * (flight recorder; interrupts would be off for 100-250 ms). Pending snapshots
 * are written once the app is idle again. */
void usbnic_set_busy(bool busy);

/* Softer than busy: the app would like flash writes kept away for now (a
 * host client is talking to it, a keep-alive is set), but nothing breaks if
 * one lands. Only the flight recorder looks at it: its writes wait, and after
 * holding one write for 5 minutes (QUIET_CAP_MS, core/diag/quiet_gate.h)
 * that write goes ahead at a moment the app's quiet_break_ok() agrees to,
 * then the hold resumes. Unlike busy it does not refuse firmware updates,
 * delay the trial's buy, or block bootsel. Main loop only; may be set every
 * pass. /api/info "rec_quiet" shows the state. */
void usbnic_set_quiet_wanted(bool want);

/* Reboot into the bootloader, as POST /api/bootsel does: from the next
 * main-loop pass, the app's shutdown() runs and then the reboot. */
void usbnic_request_bootloader(void);

/* Why a bootloader reboot would be ignored now (a firmware update is
 * running, or the new image is on trial), or NULL if it may go ahead. */
const char *usbnic_bootloader_blocked(void);

/* ------------------------------------------------------------- data source
 *
 * Where an action's bulk data (an SVF file, a flash image, ...) comes from.
 * Today the only source is the body of the POST that started the action,
 * streamed through a small ring: when the ring is full the core holds the
 * TCP window closed, so the upload runs at the speed the action reads. Later
 * sources (a file on SD or in flash, phase 7) implement the same calls; an
 * action never sees HTTP.
 */
typedef struct usbnic_source usbnic_source_t;

/* Copy up to max bytes that are available now; returns 0 if none are (yet).
 * Never blocks: call again from the next task(). */
size_t usbnic_source_read(usbnic_source_t *s, void *buf, size_t max);
/* Total length in bytes, or 0 if unknown. */
uint32_t usbnic_source_size(const usbnic_source_t *s);

typedef enum {
    USBNIC_SRC_MORE,          /* more data will come (read may still return 0) */
    USBNIC_SRC_END,           /* every byte has been read */
    USBNIC_SRC_FAILED,        /* ended early (upload aborted, read error) */
} usbnic_source_state_t;
usbnic_source_state_t usbnic_source_state(const usbnic_source_t *s);

/* ----------------------------------------------------------------- actions
 *
 * Everything a user can trigger in an app is registered once as an action.
 * The page, scripts, the companion app and (phase 7) the handheld menu all
 * start it the same way. No app feature lives only inside a page handler.
 *
 * HTTP (all JSON; POSTs pass the token + Host + Origin guard, GETs the Host check):
 *   GET  /api/actions           [{"id","title","flags":[...]}], plus "job" (as below)
 *   POST /api/action/<id>       start. Parameters: form-encoded ("a=1&b=x"),
 *                               from the query string, or from the body when
 *                               the action takes no source (<= 256 bytes).
 *                               With USBNIC_ACT_NEEDS_SOURCE the body IS the
 *                               source (Content-Length required).
 *                               200 {"ok":true,"job":N,"state":...}: started
 *                               (for a source action, answered when the whole
 *                               body is in; the job may still be running).
 *                               409 {"ok":false,"why":"busy","job":N}: another
 *                               job is running. 404 unknown id. 400 bad params.
 *   GET  /api/job               {"job":N,"action":id,"state":"idle|running|done",
 *                               "percent","step","pass","message","bytes","size"}
 *                               Cheap (no allocation beyond one small buffer):
 *                               poll it at a few Hz. The last result stays
 *                               until the next job starts, so a page reload
 *                               still shows it.
 *   POST /api/job/cancel        cancel the running job (200 even if none).
 *
 * One job runs at a time.
 *
 * Link policy (until phase 7, handheld mode): when the USB link goes down
 * (unplug, suspend, host driver stops), the running job is cancelled. A job
 * fed by an upload cannot continue anyway. Phase 7 runs jobs without any
 * host and revisits this per action; the rule lives in one place,
 * jobs_on_net() in core/app/app_glue.c.
 */

/* flags */
#define USBNIC_ACT_NEEDS_SOURCE   (1u << 0)   /* the request body is the data source */
#define USBNIC_ACT_WRITES_TARGET  (1u << 1)   /* changes the attached target: the UI asks
                                                 for confirmation (no core behaviour yet) */

typedef struct {
    uint32_t         id;      /* job number, counts from 1 per boot */
    const char      *params;  /* form-encoded parameters, "" if none */
    usbnic_source_t *src;     /* NULL unless USBNIC_ACT_NEEDS_SOURCE */
} usbnic_job_t;

/* Parameter from job->params (no %-decoding: values are plain tokens).
 * 1 found; 0 absent; -1 present but longer than outmax - 1: out is "", never
 * a truncated value. Refuse the start (400) on -1; a validator that rejects
 * "" does that by itself when called on any non-zero result. */
int usbnic_job_param(const usbnic_job_t *job, const char *name, char *out, size_t outmax);

typedef struct {
    const char *id;           /* "probe.consume", "jtag.play_svf": [a-z0-9._-] */
    const char *title;        /* shown in the page and the handheld menu */
    uint32_t    flags;
    /* Start the job. Must not block. Return 0 when started, or an HTTP
     * status (400 bad parameters, 409 target not ready, ...) to refuse; then
     * no job exists (usbnic_action_why() gives the reason). The job pointer stays valid until the job is done.
     * A short action may call usbnic_action_done() before returning. */
    int  (*start)(const usbnic_job_t *job);
    /* Stop now: leave pins and the target in a safe state, release buffers.
     * Called for POST /api/job/cancel, and when the source FAILS (upload
     * aborted) or the USB link goes down. The core then records the job as
     * failed ("cancelled", "upload aborted", ...) unless the action already
     * called usbnic_action_done(). May be NULL for actions that finish in
     * start(). */
    void (*cancel)(void);
} usbnic_action_t;

/* Reason for a refusal, from start() before it returns an error status: sent
 * as "why" in the response (copied, up to 63 characters; default "refused"). */
void usbnic_action_why(const char *why);

/* Register from init(); the struct must stay valid (static const). Up to
 * USBNIC_MAX_ACTIONS (16). */
void usbnic_action_register(const usbnic_action_t *a);

/* Report from the running job (from task() or start()). step is copied
 * (up to 47 characters). Ignored if no job is running. */
void usbnic_action_progress(uint8_t percent, const char *step);
/* End the running job. message is copied (up to 79 characters). After this
 * the action must not touch the job or its source any more. */
void usbnic_action_done(bool pass, const char *message);

#endif /* USBNIC_APP_H */
