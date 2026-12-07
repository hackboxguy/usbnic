// SPDX-License-Identifier: Apache-2.0
// From the tapster project (firmware/common/core.c, the owner's own code),
// brought into usbnic under Apache-2.0 (plan section 8, phase 2b).
//
// Portable tapster core. See tapster_core.h and the tapster project's
// docs/spec.md. usbnic additions (marked USBNIC): tapster_core_active(),
// tapster_core_disarm_for_reboot(), tapster_core_reboot_pending(); the
// BOOTLOADER command uses the same disarm, unchanged in behaviour.
//
// Concurrency model: everything runs in the main loop except
// tapster_core_timer_fire(), which runs in the timer interrupt and owns the pulse
// edges. Data shared with it (jobs, the message queue, pin writes) is only
// touched from the main loop inside tapster_hal_irq_save()/tapster_hal_irq_restore().

#include "tapster_core.h"
#include "tapster_hal.h"

#include <stdbool.h>
#include <string.h>

#define QUEUE_LEN            64      // messages
#define START_DELAY_US       50      // first edge of a PULSE job after the command
#define EDGE_SLACK_US        3       // treat edges this close as due now
#define ALIVE_WINDOW_US      1000000 // MCU_PULSE: 2 edges within this = tip armed
#define CHECK_TIME_MS        1200    // TIP_INIT: how long to look for MCU_PULSE edges
#define DEFAULT_MAX_PRESS_MS 10000
#define REBOOT_WAIT_MS       200
#define QUIET_OUT_MS         2000    // USBNIC: quiet wanted this long after an OUT report
#define QUIET_GAP_MS         20      // USBNIC: a capped write only in a gap this long

// ---- State -----------------------------------------------------------------

typedef struct {
    bool     active;
    uint8_t  mask;      // tips switched together
    uint8_t  seq;       // command seq, echoed in events
    uint8_t  level;     // current PULSE level
    bool     infinite;
    uint16_t remaining; // pulses still to finish (if !infinite)
    uint16_t done;      // completed pulses
    uint32_t width_us;
    uint32_t period_us;
    uint64_t rise_us;   // scheduled time of the current/next rising edge
    uint64_t next_us;   // next edge
    bool     web;       // USBNIC: started by a web action: no HID events
    uint64_t rise_at;   // USBNIC: actual time of the last rising edge
} job_t;

enum {
    I_IDLE = 0,
    I_CHECK0,
    I_PLAY1_PRESS, I_PLAY1_SETTLE, I_CHECK1,
    I_ON_PRESS, I_ON_SETTLE, I_PLAY2_PRESS, I_PLAY2_SETTLE, I_CHECK2,
    I_DONE,
};

typedef struct {
    uint16_t press_ms;
    uint16_t settle_ms;
    int8_t   job;           // index into jobs[], -1 = none
    bool     manual_high;
    uint64_t manual_since;
    // USBNIC: ON / PLAY held by SET_LEVEL (max press, host timeout, ABORT);
    // as tapster 0.3.0's core: one timer per tip, from the first button held
    uint8_t  btn_held;      // BTN_ON | BTN_PLAY
    uint64_t btn_since;
    // MCU_PULSE readback
    bool     rb_level;
    uint8_t  rb_edges;
    uint64_t rb_edge[2];    // [0] latest edge, [1] the one before
    // TIP_INIT
    uint8_t  ist;
    uint64_t ist_t;
    bool     ok;
    bool     verified;
    bool     armed;
} tip_t;

static const tp_board_t *B;
static job_t   jobs[TP_MAX_TIPS];
static tip_t   tips[TP_MAX_TIPS];

static uint8_t           queue[QUEUE_LEN][TP_MSG_SIZE];
static volatile uint16_t q_head, q_tail;
static volatile uint16_t q_lost;

static uint16_t ev_mask = TP_EVMASK_ALL;
static uint16_t max_press_ms = DEFAULT_MAX_PRESS_MS;

static uint8_t probe_mode = TP_PROBE_OFF;
static uint8_t probe_arg;

static bool    init_active;
static uint8_t init_mask, init_seq;

static uint8_t  reboot_state; // 0 none, 1 disarming, 2 waiting
static uint64_t reboot_t;
static uint8_t  reboot_disarm;
static int16_t  time_seq_inflight = -1; // TIME response in the report being sent

// USBNIC: web actions (tapster.c). The command being handled comes from the
// web side; its jobs emit no HID events and are counted here instead.
static bool     web_cmd;
static bool     init_web;
static volatile uint16_t web_done;        // pulses finished by the web job
static volatile bool     web_pulsing;     // a web pulse job is active
static volatile uint32_t last_width_us;   // measured, any job
#define BTN_ON   (1u << 0)
#define BTN_PLAY (1u << 1)

// USBNIC: host keep-alive (SET_HOST_TIMEOUT)
static uint16_t host_timeout_ms;          // 0 = off
static uint64_t last_out_us;              // last HID OUT report
static bool     out_seen;                 // an OUT report has arrived since init
static uint64_t quiet_ref_us;             // last OUT report, or last poll with the tip active
static uint32_t host_timeouts;            // expiries since boot

// USBNIC: web disarm (press ON on a playing tip, then check it stopped)
static uint8_t  disarm_state;             // 0 none, 1 pressing, 2 checking
static uint8_t  disarm_mask, disarm_pressed, disarm_ok;
static uint64_t disarm_t;

// ---- Helpers ---------------------------------------------------------------

static uint64_t ms(uint32_t v) { return (uint64_t)v * 1000u; }

static void TP_RAMFUNC(q_push)(const uint8_t *m)
{
    uint32_t s = tapster_hal_irq_save();
    uint16_t next = (uint16_t)((q_head + 1) % QUEUE_LEN);
    if (next == q_tail) {
        if (q_lost < 0xFFFF)
            q_lost++;
    } else {
        memcpy(queue[q_head], m, TP_MSG_SIZE);
        q_head = next;
    }
    tapster_hal_irq_restore(s);
}

static void respond(uint8_t cmd, uint8_t seq, uint8_t status, const uint8_t *data, int n)
{
    uint8_t m[TP_MSG_SIZE] = {TP_RESPONSE(cmd), seq, status};
    if (data && n > 0)
        memcpy(&m[3], data, n > 5 ? 5 : (size_t)n);
    q_push(m);
}

static void TP_RAMFUNC(event)(uint8_t op, uint8_t seq, uint16_t maskbit, const uint8_t *args, int n)
{
    if (!(ev_mask & maskbit))
        return;
    uint8_t m[TP_MSG_SIZE] = {op, seq};
    memcpy(&m[2], args, n > 6 ? 6 : (size_t)n);
    q_push(m);
}

static bool tip_valid_mask(uint8_t mask)
{
    return mask != 0 && (mask >> B->ntips) == 0;
}

static bool TP_RAMFUNC(probe_mirrors)(uint8_t tipmask)
{
    return B->probe_pin != TP_NO_PIN && probe_mode == TP_PROBE_MIRROR &&
           (tipmask & (1u << probe_arg));
}

// Pin mask of the PULSE lines of `tipmask` (+ PROBE when it mirrors one of them).
static uint32_t TP_RAMFUNC(pulse_pins)(uint8_t tipmask)
{
    uint32_t m = 0;
    for (int i = 0; i < B->ntips; i++)
        if ((tipmask & (1u << i)) && B->tips[i].pulse != TP_NO_PIN)
            m |= 1u << B->tips[i].pulse;
    if (probe_mirrors(tipmask))
        m |= 1u << B->probe_pin;
    return m;
}

static void set_pulse_level(uint8_t tipmask, bool high)
{
    uint32_t m = pulse_pins(tipmask);
    tapster_hal_pins_write(m, high ? m : 0);
}

static bool tip_alive(int i, uint64_t now)
{
    const tip_t *t = &tips[i];
    return B->tips[i].mcu_pulse != TP_NO_PIN && t->rb_edges >= 2 &&
           now - t->rb_edge[1] < ALIVE_WINDOW_US;
}

uint8_t tapster_core_alive_mask(void)
{
    uint64_t now = tapster_hal_now_us();
    uint8_t m = 0;
    for (int i = 0; i < B->ntips; i++)
        if (tip_alive(i, now))
            m |= 1u << i;
    return m;
}

uint8_t tapster_core_busy_mask(void)
{
    uint8_t m = 0;
    for (int i = 0; i < B->ntips; i++)
        if (tips[i].job >= 0 || (tips[i].ist != I_IDLE && tips[i].ist != I_DONE))
            m |= 1u << i;
    if (disarm_state) // USBNIC
        m |= disarm_mask;
    return m;
}

// ---- Pulse scheduler -------------------------------------------------------

static void TP_RAMFUNC(rearm_locked)(void)
{
    bool any = false;
    uint64_t next = 0;
    for (int j = 0; j < TP_MAX_TIPS; j++) {
        if (jobs[j].active && (!any || jobs[j].next_us < next)) {
            next = jobs[j].next_us;
            any = true;
        }
    }
    if (any)
        tapster_hal_timer_arm(next);
    else
        tapster_hal_timer_cancel();
}

static void TP_RAMFUNC(free_job_locked)(int j)
{
    for (int i = 0; i < B->ntips; i++)
        if (jobs[j].mask & (1u << i))
            tips[i].job = -1;
    jobs[j].active = false;
    if (jobs[j].web) // USBNIC
        web_pulsing = false;
}

static void TP_RAMFUNC(pulse_done_event)(const job_t *j, uint8_t mask)
{
    if (j->web) { // USBNIC: counted for the web action, not sent over HID
        web_done = j->done;
        return;
    }
    uint8_t a[3] = {mask};
    tp_put_u16(&a[1], j->done);
    event(TP_EV_PULSE_DONE, j->seq, TP_EVMASK_PULSE_DONE, a, 3);
}

void TP_RAMFUNC(tapster_core_timer_fire)(void)
{
    for (int pass = 0; pass < 4; pass++) {
        uint64_t now = tapster_hal_now_us();
        uint8_t rise = 0, fall = 0;
        int     due[TP_MAX_TIPS], ndue = 0;
        int     finished[TP_MAX_TIPS], nfin = 0;

        for (int j = 0; j < TP_MAX_TIPS; j++) {
            job_t *jb = &jobs[j];
            if (!jb->active || jb->next_us > now + EDGE_SLACK_US)
                continue;
            due[ndue++] = j;
            if (jb->level == 0) {
                jb->level = 1;
                rise |= jb->mask;
                jb->next_us = jb->rise_us + jb->width_us;
            } else {
                jb->level = 0;
                fall |= jb->mask;
                jb->done++;
                if (!jb->infinite && --jb->remaining == 0) {
                    finished[nfin++] = j;
                } else {
                    jb->rise_us += jb->period_us;
                    jb->next_us = jb->rise_us;
                }
            }
        }
        if (!ndue)
            break;

        uint32_t rm = pulse_pins(rise), fm = pulse_pins(fall);
        tapster_hal_pins_write(rm | fm, rm);
        uint64_t t64 = tapster_hal_now_us();
        uint32_t t = (uint32_t)t64;

        // Time each falling edge from the actual rising edge, so a late rise
        // (interrupt latency) never shortens the pulse.
        for (int k = 0; k < ndue; k++) {
            job_t *jb = &jobs[due[k]];
            if (jb->active && jb->level == 1 && t64 > jb->rise_us)
                jb->next_us = t64 + jb->width_us;
            // USBNIC: measured width (from the actual edges), web progress
            if (jb->level == 1)
                jb->rise_at = t64;
            else
                last_width_us = (uint32_t)(t64 - jb->rise_at);
            if (jb->web)
                web_done = jb->done;
        }

        for (int k = 0; k < ndue; k++) {
            job_t *jb = &jobs[due[k]];
            for (int i = 0; i < B->ntips; i++) {
                if (!(jb->mask & (1u << i)) || jb->web) // USBNIC: no HID events for web jobs
                    continue;
                uint8_t a[6] = {(uint8_t)i, jb->level};
                tp_put_u32(&a[2], t);
                event(TP_EV_EDGE, jb->seq, TP_EVMASK_EDGE, a, 6);
            }
        }
        for (int k = 0; k < nfin; k++) {
            pulse_done_event(&jobs[finished[k]], jobs[finished[k]].mask);
            free_job_locked(finished[k]);
        }
    }
    rearm_locked();
}

static uint8_t cmd_pulse(const uint8_t *m)
{
    uint8_t  mask   = m[2];
    uint32_t width  = (uint32_t)tp_get_u16(&m[3]) * TP_PULSE_UNIT_US;
    uint32_t period = (uint32_t)tp_get_u16(&m[5]) * TP_PULSE_UNIT_US;
    uint8_t  count  = m[7];

    if (!tip_valid_mask(mask) || width == 0)
        return TP_BAD_ARG;
    if (count != 1 && period <= width)
        return TP_BAD_ARG;
    if (width > ms(max_press_ms))
        return TP_LIMIT;
    if (tapster_core_busy_mask() & mask)
        return TP_BUSY;
    for (int i = 0; i < B->ntips; i++)
        if ((mask & (1u << i)) && tips[i].manual_high)
            return TP_BUSY;

    uint32_t s = tapster_hal_irq_save();
    int j = 0;
    while (j < TP_MAX_TIPS && jobs[j].active)
        j++;
    if (j == TP_MAX_TIPS) {
        tapster_hal_irq_restore(s);
        return TP_BUSY;
    }
    job_t *jb = &jobs[j];
    memset(jb, 0, sizeof(*jb));
    jb->active    = true;
    jb->mask      = mask;
    jb->seq       = m[1];
    jb->width_us  = width;
    jb->period_us = period;
    jb->infinite  = (count == 0);
    jb->remaining = count;
    jb->web       = web_cmd; // USBNIC
    if (web_cmd) {
        web_done = 0;
        web_pulsing = true;
    }
    jb->rise_us   = tapster_hal_now_us() + START_DELAY_US;
    jb->next_us   = jb->rise_us;
    for (int i = 0; i < B->ntips; i++)
        if (mask & (1u << i))
            tips[i].job = (int8_t)j;
    rearm_locked();
    tapster_hal_irq_restore(s);
    return TP_OK;
}

// USBNIC: release ON / PLAY held by SET_LEVEL on these tips
static void release_held_buttons(uint8_t mask)
{
    for (int i = 0; i < B->ntips; i++) {
        if (!(mask & (1u << i)))
            continue;
        if (tips[i].btn_held & BTN_ON)
            tapster_hal_pin_button(B->tips[i].on, false);
        if (tips[i].btn_held & BTN_PLAY)
            tapster_hal_pin_button(B->tips[i].play, false);
        tips[i].btn_held = 0;
    }
}

static uint8_t held_mask(void)
{
    uint8_t m = 0;
    for (int i = 0; i < B->ntips; i++)
        if (tips[i].manual_high || tips[i].btn_held)
            m |= 1u << i;
    return m;
}

static void abort_tips(uint8_t mask)
{
    uint32_t s = tapster_hal_irq_save();
    for (int j = 0; j < TP_MAX_TIPS; j++) {
        job_t *jb = &jobs[j];
        uint8_t hit = jb->active ? (jb->mask & mask) : 0;
        if (!hit)
            continue;
        set_pulse_level(hit, false);
        pulse_done_event(jb, hit);
        for (int i = 0; i < B->ntips; i++)
            if (hit & (1u << i))
                tips[i].job = -1;
        jb->mask &= (uint8_t)~hit;
        if (!jb->mask) {
            jb->active = false;
            if (jb->web) // USBNIC
                web_pulsing = false;
        }
    }
    rearm_locked();
    tapster_hal_irq_restore(s);

    for (int i = 0; i < B->ntips; i++) {
        if (!(mask & (1u << i)))
            continue;
        if (tips[i].manual_high) {
            set_pulse_level(1u << i, false);
            tips[i].manual_high = false;
        }
        release_held_buttons(1u << i); // USBNIC
        if (tips[i].ist != I_IDLE && tips[i].ist != I_DONE) {
            tapster_hal_pin_button(B->tips[i].on, false);
            tapster_hal_pin_button(B->tips[i].play, false);
            tips[i].ist = I_DONE;
            tips[i].ok = false;
        }
        if (disarm_state && (disarm_mask & (1u << i))) { // USBNIC
            tapster_hal_pin_button(B->tips[i].on, false);
            disarm_mask &= (uint8_t)~(1u << i);
            if (!disarm_mask)
                disarm_state = 0;
        }
    }
}

// ---- TIP_INIT state machine ------------------------------------------------

static void init_enter(int i, uint8_t st, uint64_t now)
{
    tip_t *t = &tips[i];
    const tp_tip_cfg_t *c = &B->tips[i];
    t->ist = st;
    t->ist_t = now;
    switch (st) {
    case I_PLAY1_PRESS:
    case I_PLAY2_PRESS:
        tapster_hal_pin_button(c->play, true);
        break;
    case I_ON_PRESS:
        tapster_hal_pin_button(c->on, true);
        break;
    default:
        break;
    }
}

static void init_finish(int i, bool ok, bool verified, uint64_t now)
{
    tips[i].ok = ok;
    tips[i].verified = verified;
    tips[i].armed = ok;
    init_enter(i, I_DONE, now);
}

static void init_step(int i, uint64_t now)
{
    tip_t *t = &tips[i];
    const tp_tip_cfg_t *c = &B->tips[i];
    uint64_t el = now - t->ist_t;
    bool readback = c->mcu_pulse != TP_NO_PIN;

    switch (t->ist) {
    case I_CHECK0:
    case I_CHECK1:
    case I_CHECK2:
        if (tip_alive(i, now)) {
            init_finish(i, true, true, now);
        } else if (el >= ms(CHECK_TIME_MS)) {
            if (t->ist == I_CHECK0)
                init_enter(i, I_PLAY1_PRESS, now);
            else if (t->ist == I_CHECK1)
                init_enter(i, I_ON_PRESS, now);
            else
                init_finish(i, false, true, now);
        }
        break;
    case I_PLAY1_PRESS:
    case I_ON_PRESS:
    case I_PLAY2_PRESS:
        if (el >= ms(t->press_ms)) {
            tapster_hal_pin_button(t->ist == I_ON_PRESS ? c->on : c->play, false);
            init_enter(i, (uint8_t)(t->ist + 1), now); // -> matching SETTLE
        }
        break;
    case I_PLAY1_SETTLE:
        if (el >= ms(t->settle_ms))
            init_enter(i, I_CHECK1, now);
        break;
    case I_ON_SETTLE:
        if (el >= ms(t->settle_ms))
            init_enter(i, I_PLAY2_PRESS, now);
        break;
    case I_PLAY2_SETTLE:
        if (el >= ms(t->settle_ms)) {
            if (readback)
                init_enter(i, I_CHECK2, now);
            else
                init_finish(i, true, false, now); // executed, not verified
        }
        break;
    default:
        break;
    }
}

static uint8_t cmd_tip_init(const uint8_t *m)
{
    uint8_t mask = m[2];
    if (!tip_valid_mask(mask))
        return TP_BAD_ARG;
    if (init_active || (tapster_core_busy_mask() & mask))
        return TP_BUSY;
    for (int i = 0; i < B->ntips; i++)
        if ((mask & (1u << i)) && (B->tips[i].on == TP_NO_PIN || B->tips[i].play == TP_NO_PIN))
            return TP_UNSUPPORTED;

    uint64_t now = tapster_hal_now_us();
    release_held_buttons(mask); // USBNIC: TIP_INIT drives ON / PLAY itself
    init_active = true;
    init_web = web_cmd; // USBNIC
    init_mask = mask;
    init_seq = m[1];
    for (int i = 0; i < B->ntips; i++) {
        if (!(mask & (1u << i)))
            continue;
        tips[i].ok = tips[i].verified = tips[i].armed = false;
        set_pulse_level(1u << i, false);
        init_enter(i, B->tips[i].mcu_pulse != TP_NO_PIN ? I_CHECK0 : I_ON_PRESS, now);
    }
    return TP_OK;
}

// ---- Commands --------------------------------------------------------------

static void cmd_get_info(const uint8_t *m)
{
    uint8_t page = m[2], d[5] = {0};
    if (page == 0) {
        d[0] = TP_PROTO_MAJOR; d[1] = TP_PROTO_MINOR; d[2] = B->variant;
        d[3] = B->ntips; d[4] = B->report_size;
    } else if (page == 1) {
        tp_put_u32(&d[0], B->features);
        d[4] = 1; // ~1 us timer resolution, in units of 1000 ns
    } else if (page == 2) {
        d[0] = B->fw_major; d[1] = B->fw_minor; d[2] = B->fw_patch;
        tp_put_u16(&d[3], B->fw_build);
    } else if (page >= 3 && page < 3 + B->ntips) {
        int i = page - 3;
        const tp_tip_cfg_t *c = &B->tips[i];
        d[0] = (uint8_t)((c->pulse != TP_NO_PIN ? TP_TIPSIG_PULSE : 0) |
                         (c->on != TP_NO_PIN ? TP_TIPSIG_ON : 0) |
                         (c->play != TP_NO_PIN ? TP_TIPSIG_PLAY : 0) |
                         (c->mcu_pulse != TP_NO_PIN ? TP_TIPSIG_MCU_PULSE : 0));
        tp_put_u16(&d[1], tips[i].press_ms);
        tp_put_u16(&d[3], tips[i].settle_ms);
    } else {
        respond(m[0], m[1], TP_BAD_ARG, NULL, 0);
        return;
    }
    respond(m[0], m[1], TP_OK, d, 5);
}

static uint8_t cmd_set_level(const uint8_t *m)
{
    uint8_t mask = m[2], sig = m[3], level = m[4];
    if (!tip_valid_mask(mask) || level > 1)
        return TP_BAD_ARG;
    if (tapster_core_busy_mask() & mask)
        return TP_BUSY;
    uint64_t now = tapster_hal_now_us();
    for (int i = 0; i < B->ntips; i++) {
        if (!(mask & (1u << i)))
            continue;
        const tp_tip_cfg_t *c = &B->tips[i];
        int pin = sig == TP_SIG_PULSE ? c->pulse : sig == TP_SIG_ON ? c->on :
                  sig == TP_SIG_PLAY ? c->play : TP_NO_PIN;
        if (sig > TP_SIG_PLAY)
            return TP_BAD_ARG;
        if (pin == TP_NO_PIN)
            return TP_UNSUPPORTED;
    }
    for (int i = 0; i < B->ntips; i++) {
        if (!(mask & (1u << i)))
            continue;
        const tp_tip_cfg_t *c = &B->tips[i];
        if (sig == TP_SIG_PULSE) {
            uint32_t s = tapster_hal_irq_save();
            set_pulse_level(1u << i, level);
            tapster_hal_irq_restore(s);
            tips[i].manual_high = level;
            tips[i].manual_since = now;
        } else {
            tapster_hal_pin_button(sig == TP_SIG_ON ? c->on : c->play, level);
            uint8_t bit = sig == TP_SIG_ON ? BTN_ON : BTN_PLAY; // USBNIC: max press, host timeout
            if (level) {
                if (!tips[i].btn_held)
                    tips[i].btn_since = now;
                tips[i].btn_held |= bit;
            } else {
                tips[i].btn_held &= (uint8_t)~bit;
            }
        }
    }
    return TP_OK;
}

static uint8_t cmd_set_probe(const uint8_t *m)
{
    if (B->probe_pin == TP_NO_PIN)
        return TP_UNSUPPORTED;
    uint8_t mode = m[2], arg = m[3];
    if (mode > TP_PROBE_MANUAL || (mode == TP_PROBE_MIRROR && arg >= B->ntips) ||
        (mode == TP_PROBE_MANUAL && arg > 1))
        return TP_BAD_ARG;
    uint32_t s = tapster_hal_irq_save();
    probe_mode = mode;
    probe_arg = arg;
    uint32_t pm = 1u << B->probe_pin;
    tapster_hal_pins_write(pm, (mode == TP_PROBE_MANUAL && arg) ? pm : 0);
    tapster_hal_irq_restore(s);
    return TP_OK;
}

static void handle_msg(const uint8_t *m)
{
    uint8_t op = m[0], seq = m[1], st = TP_OK;
    uint8_t d[5] = {0};

    switch (op) {
    case TP_CMD_GET_INFO:
        cmd_get_info(m);
        return;
    case TP_CMD_GET_STATUS:
        d[0] = tapster_core_busy_mask();
        for (int i = 0; i < B->ntips; i++)
            if (tips[i].armed)
                d[1] |= 1u << i;
        d[2] = tapster_core_alive_mask();
        d[3] = init_active ? TP_STATUS_INIT_RUNNING : 0;
        respond(op, seq, TP_OK, d, 4);
        return;
    case TP_CMD_TIME: {
        uint64_t now = tapster_hal_now_us();
        for (int k = 0; k < 5; k++)
            d[k] = (uint8_t)(now >> (8 * k));
        respond(op, seq, TP_OK, d, 5);
        return;
    }
    case TP_CMD_SET_EVENTS:
        ev_mask = tp_get_u16(&m[2]);
        break;
    case TP_CMD_SET_LIMITS: {
        uint16_t v = tp_get_u16(&m[2]);
        if (v == 0)
            st = TP_BAD_ARG;
        else
            max_press_ms = v;
        break;
    }
    case TP_CMD_TIP_TIMING: {
        uint8_t mask = m[2];
        uint16_t press = tp_get_u16(&m[3]), settle = tp_get_u16(&m[5]);
        if (!tip_valid_mask(mask) || press == 0) {
            st = TP_BAD_ARG;
            break;
        }
        for (int i = 0; i < B->ntips; i++)
            if (mask & (1u << i)) {
                tips[i].press_ms = press;
                tips[i].settle_ms = settle;
            }
        break;
    }
    case TP_CMD_TIP_INIT:
        st = cmd_tip_init(m);
        break;
    case TP_CMD_PULSE:
        st = cmd_pulse(m);
        break;
    case TP_CMD_ABORT: {
        uint8_t mask = m[2] ? m[2] : (uint8_t)((1u << B->ntips) - 1);
        if (!web_cmd && (tapster_core_web_mask() & mask)) { // USBNIC: one owner at a time
            st = TP_BUSY;
            break;
        }
        abort_tips(mask);
        break;
    }
    case TP_CMD_SET_LEVEL:
        st = cmd_set_level(m);
        break;
    case TP_CMD_SET_PROBE:
        st = cmd_set_probe(m);
        break;
    case TP_CMD_BOOTLOADER:
        if (!(B->features & TP_FEAT_BOOTLOADER_CMD)) {
            st = TP_UNSUPPORTED;
        } else if (tp_get_u32(&m[2]) != TP_BOOTLOADER_MAGIC) {
            st = TP_BAD_ARG;
        } else if (!tapster_hal_bootloader_allowed()) {
            st = TP_BUSY;                       // USBNIC: nothing started
        } else {
            tapster_core_disarm_for_reboot();   // USBNIC: moved into a function
        }
        break;
    case TP_CMD_SET_HOST_TIMEOUT: { // USBNIC
        if (!(B->features & TP_FEAT_HOST_TIMEOUT)) {
            st = TP_UNSUPPORTED;
            break;
        }
        uint16_t v = tp_get_u16(&m[2]);
        if (v != 0 && (v < TP_HOST_TIMEOUT_MIN_MS || v > TP_HOST_TIMEOUT_MAX_MS))
            st = TP_BAD_ARG;        // state unchanged; the reply still carries it
        else
            host_timeout_ms = v;
        tp_put_u16(d, host_timeout_ms);
        respond(op, seq, st, d, 2);
        return;
    }
    case TP_CMD_TIP_POWER:
    case TP_CMD_SEQ_BEGIN:
    case TP_CMD_SEQ_STEP:
    case TP_CMD_SEQ_RUN:
    case TP_CMD_SET_CAPTURE:
        st = TP_UNSUPPORTED;
        break;
    default:
        if (op >= 0x01 && op <= 0x3F)
            st = TP_UNSUPPORTED;
        else
            return; // not a command: ignore
    }
    respond(op, seq, st, NULL, 0);
}

// ---- Public entry points ---------------------------------------------------

void tapster_core_disarm_for_reboot(void)
{
    if (reboot_state)
        return;
    // Leave every tip OFF so a floating PULSE line in the bootloader
    // cannot touch: press ON on armed tips (ON toggles PLAYING -> OFF).
    abort_tips((uint8_t)((1u << B->ntips) - 1));
    uint64_t now = tapster_hal_now_us();
    reboot_disarm = 0;
    for (int i = 0; i < B->ntips; i++)
        if (tip_alive(i, now) || tips[i].armed) {
            reboot_disarm |= 1u << i;
            tapster_hal_pin_button(B->tips[i].on, true);
        }
    reboot_state = 1;
    reboot_t = now;
}

bool tapster_core_reboot_pending(void) { return reboot_state != 0; }
uint16_t tapster_core_host_timeout_ms(void) { return host_timeout_ms; }

bool tapster_core_quiet_wanted(void)
{
    if (host_timeout_ms != 0)
        return true;
    return out_seen && tapster_hal_now_us() - quiet_ref_us < ms(QUIET_OUT_MS);
}

bool tapster_core_quiet_break_ok(void)
{
    if (tapster_core_active())
        return false;
    for (int j = 0; j < TP_MAX_TIPS; j++) // the alarm is armed only for jobs; checked anyway
        if (jobs[j].active)
            return false;
    return !out_seen || tapster_hal_now_us() - last_out_us >= ms(QUIET_GAP_MS);
}
uint32_t tapster_core_host_timeouts(void) { return host_timeouts; }

// ---- USBNIC: web actions ----------------------------------------------------

uint8_t tapster_core_web_mask(void)
{
    uint8_t m = 0;
    for (int j = 0; j < TP_MAX_TIPS; j++)
        if (jobs[j].active && jobs[j].web)
            m |= jobs[j].mask;
    if (init_active && init_web)
        m |= init_mask;
    if (disarm_state)
        m |= disarm_mask;
    return m;
}

uint8_t tapster_core_web_pulse(uint8_t mask, uint32_t width_us, uint32_t period_us, uint8_t count)
{
    uint8_t m[TP_MSG_SIZE] = {TP_CMD_PULSE, 0, mask};
    if (width_us % TP_PULSE_UNIT_US || period_us % TP_PULSE_UNIT_US ||
        width_us / TP_PULSE_UNIT_US > 0xFFFF || period_us / TP_PULSE_UNIT_US > 0xFFFF)
        return TP_BAD_ARG;
    tp_put_u16(&m[3], (uint16_t)(width_us / TP_PULSE_UNIT_US));
    tp_put_u16(&m[5], (uint16_t)(period_us / TP_PULSE_UNIT_US));
    m[7] = count;
    web_cmd = true;
    uint8_t st = cmd_pulse(m);
    web_cmd = false;
    return st;
}

uint8_t tapster_core_web_init(uint8_t mask)
{
    uint8_t m[TP_MSG_SIZE] = {TP_CMD_TIP_INIT, 0, mask};
    web_cmd = true;
    uint8_t st = cmd_tip_init(m);
    web_cmd = false;
    return st;
}

// Never presses blind: with a readback line, ON is pressed only on a tip
// that is playing (alive); a tip that is not is left as it is. Without
// one, only on a tip that TIP_INIT armed.
uint8_t tapster_core_web_disarm(uint8_t mask)
{
    if (!tip_valid_mask(mask))
        return TP_BAD_ARG;
    if (init_active || disarm_state || (tapster_core_busy_mask() & mask))
        return TP_BUSY;
    uint64_t now = tapster_hal_now_us();
    disarm_mask = mask;
    disarm_pressed = disarm_ok = 0;
    for (int i = 0; i < B->ntips; i++) {
        if (!(mask & (1u << i)))
            continue;
        bool rb = B->tips[i].mcu_pulse != TP_NO_PIN;
        if (B->tips[i].on != TP_NO_PIN && (rb ? tip_alive(i, now) : tips[i].armed)) {
            tapster_hal_pin_button(B->tips[i].on, true);
            disarm_pressed |= 1u << i;
        }
    }
    disarm_state = 1;
    disarm_t = now;
    return TP_OK;
}

void tapster_core_web_abort(void)
{
    uint8_t m = tapster_core_web_mask();
    if (m)
        abort_tips(m);
}

void tapster_core_web_status(tapster_web_status_t *s)
{
    s->pulsing = web_pulsing;
    s->pulses = web_done;
    s->last_width_us = last_width_us;
    s->init_running = init_active && init_web;
    s->disarm_running = disarm_state != 0;
    s->disarm_pressed = disarm_pressed;
    s->disarm_ok = disarm_ok;
    s->init_ok = s->init_verified = 0;
    for (int i = 0; i < B->ntips; i++) {
        if (tips[i].ok)
            s->init_ok |= 1u << i;
        if (tips[i].verified)
            s->init_verified |= 1u << i;
    }
}

bool tapster_core_active(void)
{
    if (tapster_core_busy_mask() || init_active || reboot_state || disarm_state)
        return true;
    return held_mask() != 0; // USBNIC: held ON / PLAY count as well
}

uint8_t tapster_core_armed_mask(void)
{
    uint8_t m = 0;
    for (int i = 0; i < B->ntips; i++)
        if (tips[i].armed)
            m |= 1u << i;
    return m;
}

void tapster_core_init(const tp_board_t *board)
{
    B = board;
    memset(jobs, 0, sizeof(jobs));
    memset(tips, 0, sizeof(tips));
    uint64_t now = tapster_hal_now_us();
    for (int i = 0; i < B->ntips; i++) {
        tips[i].job = -1;
        tips[i].press_ms = B->tips[i].press_ms;
        tips[i].settle_ms = B->tips[i].settle_ms;
        if (B->tips[i].mcu_pulse != TP_NO_PIN)
            tips[i].rb_level = tapster_hal_pin_read(B->tips[i].mcu_pulse);
        tips[i].ist_t = now;
    }
    q_head = q_tail = q_lost = 0;
    host_timeout_ms = 0;    // USBNIC: keep-alive off after power-on
    last_out_us = now;
    out_seen = false;       // USBNIC: no client yet (the quiet rule)
}

void tapster_core_handle_report(const uint8_t *buf, size_t len)
{
    last_out_us = tapster_hal_now_us(); // USBNIC: any OUT report is a keep-alive
    quiet_ref_us = last_out_us;
    out_seen = true;
    for (size_t off = 0; off + TP_MSG_SIZE <= len; off += TP_MSG_SIZE) {
        if (buf[off] == 0)
            break;
        handle_msg(&buf[off]);
    }
}

void tapster_core_poll(void)
{
    uint64_t now = tapster_hal_now_us();

    // USBNIC: the quiet window runs from the last report or from the end of
    // the activity, whichever is later: a client that started TIP_INIT or a
    // slow train sends nothing until the done event, then its next command.
    if (tapster_core_active())
        quiet_ref_us = now;

    // MCU_PULSE readback edge tracking
    for (int i = 0; i < B->ntips; i++) {
        tip_t *t = &tips[i];
        if (B->tips[i].mcu_pulse == TP_NO_PIN)
            continue;
        bool lvl = tapster_hal_pin_read(B->tips[i].mcu_pulse);
        if (lvl != t->rb_level) {
            t->rb_level = lvl;
            t->rb_edge[1] = t->rb_edge[0];
            t->rb_edge[0] = now;
            if (t->rb_edges < 2)
                t->rb_edges++;
        }
    }

    // TIP_INIT
    if (init_active) {
        bool all_done = true;
        for (int i = 0; i < B->ntips; i++) {
            if (!(init_mask & (1u << i)))
                continue;
            init_step(i, now);
            if (tips[i].ist != I_DONE)
                all_done = false;
        }
        if (all_done) {
            uint8_t a[3] = {init_mask, 0, 0};
            for (int i = 0; i < B->ntips; i++) {
                if (!(init_mask & (1u << i)))
                    continue;
                if (tips[i].ok)
                    a[1] |= 1u << i;
                if (tips[i].verified)
                    a[2] |= 1u << i;
            }
            init_active = false;
            if (!init_web) // USBNIC: a web arm reads the result from tips[]
                event(TP_EV_INIT_DONE, init_seq, TP_EVMASK_INIT_DONE, a, 3);
        }
    }

    // Safety: manual PULSE held too long
    for (int i = 0; i < B->ntips; i++) {
        if (tips[i].manual_high && now - tips[i].manual_since > ms(max_press_ms)) {
            uint32_t s = tapster_hal_irq_save();
            set_pulse_level(1u << i, false);
            tapster_hal_irq_restore(s);
            tips[i].manual_high = false;
            uint8_t a[2] = {(uint8_t)(1u << i), TP_SAFETY_MAX_PRESS};
            event(TP_EV_SAFETY, 0, TP_EVMASK_SAFETY, a, 2);
        }
        // USBNIC: the same guard for ON / PLAY held by SET_LEVEL
        if (tips[i].btn_held && now - tips[i].btn_since > ms(max_press_ms)) {
            release_held_buttons(1u << i);
            uint8_t a[2] = {(uint8_t)(1u << i), TP_SAFETY_MAX_PRESS};
            event(TP_EV_SAFETY, 0, TP_EVMASK_SAFETY, a, 2);
        }
    }

    // USBNIC: host keep-alive: abort HID-owned open-ended activity (endless
    // trains, a PULSE, ON or PLAY line held by SET_LEVEL) when the host has gone quiet. The same
    // release as ABORT; bounded trains, TIP_INIT and web jobs are left alone.
    if (host_timeout_ms && now - last_out_us > ms(host_timeout_ms)) {
        uint8_t mask = 0;
        for (int j = 0; j < TP_MAX_TIPS; j++)
            if (jobs[j].active && jobs[j].infinite && !jobs[j].web)
                mask |= jobs[j].mask;
        mask |= held_mask(); // a held PULSE, ON or PLAY line
        if (mask) {
            abort_tips(mask);
            host_timeouts++;
            uint8_t a[2] = {mask, TP_SAFETY_HOST_TIMEOUT};
            event(TP_EV_SAFETY, 0, TP_EVMASK_SAFETY, a, 2);
        }
    }

    // USBNIC: web disarm: release ON after press_ms, then check the tip stopped
    if (disarm_state == 1 && now - disarm_t >= ms(tips[0].press_ms)) {
        for (int i = 0; i < B->ntips; i++)
            if (disarm_pressed & (1u << i))
                tapster_hal_pin_button(B->tips[i].on, false);
        disarm_state = 2;
        disarm_t = now;
    } else if (disarm_state == 2 && now - disarm_t >= ms(CHECK_TIME_MS)) {
        for (int i = 0; i < B->ntips; i++) {
            if (!(disarm_mask & (1u << i)))
                continue;
            tips[i].armed = false;
            if (!tip_alive(i, now))
                disarm_ok |= 1u << i;
        }
        disarm_state = 0;
    }

    // BOOTLOADER: release the ON presses, wait, reboot
    if (reboot_state == 1 && now - reboot_t >= ms(tips[0].press_ms)) {
        for (int i = 0; i < B->ntips; i++)
            if (reboot_disarm & (1u << i))
                tapster_hal_pin_button(B->tips[i].on, false);
        reboot_state = 2;
        reboot_t = now;
    } else if (reboot_state == 2 && now - reboot_t >= ms(REBOOT_WAIT_MS)) {
        tapster_hal_reboot_bootloader();
    }
}

int tapster_core_take_report(uint8_t *buf, size_t size)
{
    int n = 0;
    memset(buf, 0, size);
    uint32_t s = tapster_hal_irq_save();
    if (q_lost && size >= TP_MSG_SIZE) {
        uint8_t *m = &buf[0];
        m[0] = TP_EV_OVERFLOW;
        tp_put_u16(&m[2], q_lost);
        q_lost = 0;
        n++;
    }
    while (q_tail != q_head && (size_t)(n + 1) * TP_MSG_SIZE <= size) {
        memcpy(&buf[n * TP_MSG_SIZE], queue[q_tail], TP_MSG_SIZE);
        if (queue[q_tail][0] == TP_RESPONSE(TP_CMD_TIME))
            time_seq_inflight = queue[q_tail][1];
        q_tail = (uint16_t)((q_tail + 1) % QUEUE_LEN);
        n++;
    }
    tapster_hal_irq_restore(s);
    return n;
}

void tapster_core_report_sent(uint64_t t_us)
{
    if (time_seq_inflight < 0)
        return;
    uint8_t m[TP_MSG_SIZE] = {TP_EV_TIME_TX, (uint8_t)time_seq_inflight};
    tp_put_u32(&m[4], (uint32_t)t_us);
    time_seq_inflight = -1;
    q_push(m); // not maskable: it completes the TIME exchange
}

void tapster_core_usb_lost(bool full)
{
    uint32_t s = tapster_hal_irq_save();
    for (int j = 0; j < TP_MAX_TIPS; j++) {
        job_t *jb = &jobs[j];
        if (!jb->active || !(full || jb->infinite))
            continue;
        set_pulse_level(jb->mask, false);
        free_job_locked(j);
    }
    rearm_locked();
    if (full) {
        q_head = q_tail = q_lost = 0;
        host_timeout_ms = 0;            // USBNIC: off again after reset or unmount
    }
    tapster_hal_irq_restore(s);

    for (int i = 0; i < B->ntips; i++) {
        if (tips[i].manual_high) {
            s = tapster_hal_irq_save();
            set_pulse_level(1u << i, false);
            tapster_hal_irq_restore(s);
            tips[i].manual_high = false;
        }
        release_held_buttons(1u << i); // USBNIC: like a held PULSE line
        if (!full)
            continue;
        if (B->tips[i].on != TP_NO_PIN)
            tapster_hal_pin_button(B->tips[i].on, false);
        if (B->tips[i].play != TP_NO_PIN)
            tapster_hal_pin_button(B->tips[i].play, false);
        if (tips[i].ist != I_IDLE && tips[i].ist != I_DONE)
            tips[i].ist = I_DONE;
    }
    if (full)
        init_active = false;
}
