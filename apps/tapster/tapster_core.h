// SPDX-License-Identifier: Apache-2.0
// From the tapster project (firmware/common/core.h, the owner's own code),
// brought into usbnic under Apache-2.0 (plan section 8, phase 2b).
//
//
// Portable tapster core: message parsing, command dispatch, event queue,
// pulse scheduler, TIP_INIT state machine and safety. No hardware access
// except through hal.h.

#ifndef TAPSTER_CORE_H
#define TAPSTER_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "tapster_proto.h"

#define TP_NO_PIN (-1)

typedef struct {
    int8_t   pulse;      // push-pull, active-high
    int8_t   on;         // button-style, active-low
    int8_t   play;       // button-style, active-low
    int8_t   mcu_pulse;  // input, TP_NO_PIN if not wired
    uint16_t press_ms;   // default button press length
    uint16_t settle_ms;  // default wait after a press
} tp_tip_cfg_t;

typedef struct {
    uint8_t             variant;
    uint8_t             ntips;
    const tp_tip_cfg_t *tips;
    int8_t              probe_pin;   // TP_NO_PIN if none
    uint8_t             report_size; // HID report size in bytes
    uint32_t            features;    // TP_FEAT_*
    uint8_t             fw_major, fw_minor, fw_patch;
    uint16_t            fw_build;
} tp_board_t;

// Called once at boot, after the board has put all pins in their safe state.
void tapster_core_init(const tp_board_t *board);

// Feed one received HID output report (any length; parsed in 8-byte steps).
void tapster_core_handle_report(const uint8_t *buf, size_t len);

// Main-loop housekeeping: TIP_INIT, readback sampling, safety limits.
void tapster_core_poll(void);

// Pack queued responses/events into `buf` (up to `size` bytes, multiple of 8,
// zero padded). Returns the number of messages packed (0 = nothing to send).
int tapster_core_take_report(uint8_t *buf, size_t size);

// The report last returned by tapster_core_take_report() has been delivered to the
// host (USB IN transfer complete) at device time t_us. Boards that can tell
// set TP_FEAT_TIME_TX; this then emits TIME_TX for a TIME response in it.
void tapster_core_report_sent(uint64_t t_us);

// USB bus reset / unmount (full = true): release everything, drop the queue.
// USB suspend (full = false): stop only open-ended activity — endless pulse
// trains and manually held PULSE lines; bounded trains and TIP_INIT finish.
void tapster_core_usb_lost(bool full);

// Timer interrupt entry point (see tapster_hal_timer_arm).
void tapster_core_timer_fire(void);

// For the board's status LED: bit masks of tips.
uint8_t tapster_core_busy_mask(void);
uint8_t tapster_core_alive_mask(void);

// USBNIC: anything driving the tip now or soon (a pulse job, a manually held
// PULSE line, TIP_INIT, the disarm before a reboot): the host app keeps flash
// writes (interrupts off) away while this is true.
bool tapster_core_active(void);
// USBNIC: GET_STATUS armed mask.
uint8_t tapster_core_armed_mask(void);
// USBNIC: before a reboot into the bootloader that the core did not start
// (usbnic: POST /api/bootsel): what the BOOTLOADER command does. Stops all
// activity and presses ON on armed or alive tips, so they are left OFF;
// tapster_core_poll() then releases ON after press_ms and calls
// tapster_hal_reboot_bootloader() 200 ms later. No-op if already under way.
void tapster_core_disarm_for_reboot(void);
bool tapster_core_reboot_pending(void);
// USBNIC: host keep-alive (SET_HOST_TIMEOUT): the timeout in force (0 = off)
// and how often it has expired since boot.
uint16_t tapster_core_host_timeout_ms(void);
// USBNIC: flash writes (interrupts off) are unwelcome but harmless: a HID
// client sent an OUT report in the last 2 s or the tip was active in the
// last 2 s (once any client has been seen), or the keep-alive is set. The
// host app passes it to usbnic_set_quiet_wanted() (soft, capped), unlike
// tapster_core_active() (usbnic_set_busy(), absolute).
bool tapster_core_quiet_wanted(void);
// USBNIC: may a capped write land now? Only if nothing is driven or held, no
// job (edge due, or a pulse accepted but not yet started) and no TIP_INIT,
// disarm or reboot is running, and the last OUT report is 20 ms old (not
// inside a burst such as a clock sync).
bool tapster_core_quiet_break_ok(void);
uint32_t tapster_core_host_timeouts(void);

// USBNIC: web actions (usbnic tapster.c), on the same pulse scheduler. One
// owner at a time: tips driven by a web job are busy for HID commands
// (PULSE, TIP_INIT, SET_LEVEL and ABORT answer TP_BUSY); the web side checks
// tapster_core_active() before it starts. Web jobs send no HID events.
// Return TP_OK or a TP_* status.
uint8_t tapster_core_web_pulse(uint8_t mask, uint32_t width_us, uint32_t period_us, uint8_t count);
uint8_t tapster_core_web_init(uint8_t mask);     // TIP_INIT
uint8_t tapster_core_web_disarm(uint8_t mask);   // ON on a playing tip, then check
void    tapster_core_web_abort(void);            // stop whatever the web started, now
uint8_t tapster_core_web_mask(void);             // tips owned by the web side
typedef struct {
    bool     pulsing, init_running, disarm_running;
    uint16_t pulses;           // finished by the current/last web pulse job
    uint32_t last_width_us;    // last measured pulse width, any job
    uint8_t  init_ok, init_verified;          // after TIP_INIT (masks)
    uint8_t  disarm_pressed, disarm_ok;       // ON pressed; stopped after it
} tapster_web_status_t;
void tapster_core_web_status(tapster_web_status_t *s);

#endif // TAPSTER_CORE_H
