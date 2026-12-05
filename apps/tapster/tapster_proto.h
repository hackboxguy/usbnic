// SPDX-License-Identifier: Apache-2.0
// From the tapster project (firmware/common/tapster_proto.h, the owner's own code),
// brought into usbnic under Apache-2.0 (plan section 8, phase 2b).
//
//
// tapster wire protocol — shared by firmware and host code.
// See the tapster project's docs/spec.md §5. Every HID report is a sequence of 8-byte messages:
//
//   byte 0   opcode   (0x00 = padding / end of report)
//   byte 1   seq      (chosen by the host, echoed in responses/events)
//   byte 2.. args    (little-endian)
//
// Responses: byte 0 = command | 0x80, byte 2 = status, bytes 3..7 = data.

#ifndef TAPSTER_PROTO_H
#define TAPSTER_PROTO_H

#include <stdint.h>

#define TP_USAGE_PAGE           0xFF54u
#define TP_USAGE                0x0001u

#define TP_PROTO_MAJOR          0
#define TP_PROTO_MINOR          2 // 2: SET_HOST_TIMEOUT (USBNIC)

#define TP_MSG_SIZE             8
#define TP_MAX_TIPS             8

// ---- Commands (host -> device), 0x01..0x3F --------------------------------
enum {
    TP_CMD_GET_INFO     = 0x01, // [2] page                    -> 5 bytes page data
    TP_CMD_GET_STATUS   = 0x02, //                             -> busy, armed, alive, flags
    TP_CMD_TIME         = 0x03, //                             -> device time u40 (us)
    TP_CMD_SET_EVENTS   = 0x04, // [2..3] event mask u16
    TP_CMD_SET_LIMITS   = 0x05, // [2..3] max_press_ms u16
    // USBNIC (protocol 0.2): host keep-alive. [2..3] timeout_ms u16: 0 = off
    // (default; also after power-on, USB reset or unmount), 200..60000;
    // anything else -> BAD_ARG, unchanged. Response [3..4] (OK and BAD_ARG):
    // the timeout in force, so 0xFFFF reads it. While non-zero, an
    // endless HID PULSE train or a line held by SET_LEVEL (PULSE, ON, PLAY) is aborted
    // (event SAFETY, reason HOST_TIMEOUT) when no OUT report of any kind has
    // arrived for timeout_ms; any report (e.g. GET_STATUS) is a keep-alive.
    // The value survives the client that set it (a killed tool leaves it on):
    // a client that wants run-until-abort must set 0 first.
    TP_CMD_SET_HOST_TIMEOUT = 0x06,
    TP_CMD_TIP_TIMING   = 0x10, // [2] tips, [3..4] press_ms, [5..6] settle_ms
    TP_CMD_TIP_INIT     = 0x11, // [2] tips                    -> event INIT_DONE
    TP_CMD_TIP_POWER    = 0x12, // [2] tips, [3] on
    TP_CMD_PULSE        = 0x20, // [2] tips, [3..4] width, [5..6] period (100 us units), [7] count
    TP_CMD_ABORT        = 0x21, // [2] tips (0 = all)
    TP_CMD_SET_LEVEL    = 0x22, // [2] tips, [3] signal, [4] level
    TP_CMD_SEQ_BEGIN    = 0x28,
    TP_CMD_SEQ_STEP     = 0x29,
    TP_CMD_SEQ_RUN      = 0x2A,
    TP_CMD_SET_PROBE    = 0x30, // [2] mode, [3] arg
    TP_CMD_SET_CAPTURE  = 0x31, // [2] input, [3] edges
    TP_CMD_BOOTLOADER   = 0x3F, // [2..5] magic TP_BOOTLOADER_MAGIC
};

#define TP_RESPONSE(cmd)        ((uint8_t)((cmd) | 0x80u))
#define TP_IS_RESPONSE(op)      ((op) >= 0x81u && (op) <= 0xBFu)
#define TP_IS_EVENT(op)         ((op) >= 0xC0u && (op) <= 0xFEu)
#define TP_BOOTLOADER_MAGIC     0x54415053u   // "SPAT" little-endian = 'T','A','P','S'

// ---- Response status (byte 2) --------------------------------------------
enum {
    TP_OK           = 0,
    TP_BAD_ARG      = 1,
    TP_UNSUPPORTED  = 2,
    TP_BUSY         = 3,
    TP_BAD_STATE    = 4,
    TP_LIMIT        = 5,
};

// ---- Events (device -> host), 0xC0..0xFE ---------------------------------
enum {
    TP_EV_EDGE        = 0xC0, // [2] tip, [3] level, [4..7] device time u32
    TP_EV_CAPTURE     = 0xC1, // [2] input, [3] level, [4..7] device time u32
    TP_EV_INIT_DONE   = 0xC2, // [2] tips, [3] ok mask, [4] verified mask
    TP_EV_PULSE_DONE  = 0xC3, // [2] tips, [3..4] pulses
    TP_EV_SAFETY      = 0xC4, // [2] tips, [3] reason
    TP_EV_OVERFLOW    = 0xC5, // [2..3] lost messages
    TP_EV_TIME_TX     = 0xC6, // seq = TIME's seq, [4..7] device time u32 when the
                              // report carrying the TIME response reached the host
};

// SET_EVENTS mask bits (default: all on)
#define TP_EVMASK_EDGE        (1u << 0)
#define TP_EVMASK_CAPTURE     (1u << 1)
#define TP_EVMASK_INIT_DONE   (1u << 2)
#define TP_EVMASK_PULSE_DONE  (1u << 3)
#define TP_EVMASK_SAFETY      (1u << 4)
#define TP_EVMASK_ALL         0x001Fu

// SAFETY reasons
enum {
    TP_SAFETY_MAX_PRESS = 1,
    TP_SAFETY_USB       = 2,
    TP_SAFETY_WATCHDOG  = 3,
    TP_SAFETY_HOST_TIMEOUT = 4, // USBNIC: no HID report within the host timeout
};

// SET_LEVEL signals
enum {
    TP_SIG_PULSE = 0,
    TP_SIG_ON    = 1,
    TP_SIG_PLAY  = 2,
};

// SET_PROBE modes
enum {
    TP_PROBE_OFF    = 0,
    TP_PROBE_MIRROR = 1, // arg = tip index
    TP_PROBE_MANUAL = 2, // arg = level
};

// GET_INFO page 1: feature flags
#define TP_FEAT_EDGE_TIMESTAMPS   (1u << 0)
#define TP_FEAT_TIME_SYNC         (1u << 1)
#define TP_FEAT_MULTI_TIP         (1u << 2)
#define TP_FEAT_SEQUENCE          (1u << 3)
#define TP_FEAT_PROBE_OUT         (1u << 4)
#define TP_FEAT_CAPTURE_INT       (1u << 5)
#define TP_FEAT_CAPTURE_MCU_PULSE (1u << 6)
#define TP_FEAT_TIP_POWER         (1u << 7)
#define TP_FEAT_PHOTODIODE        (1u << 8)
#define TP_FEAT_BOOTLOADER_CMD    (1u << 9)
#define TP_FEAT_TIP_READBACK      (1u << 10) // TIP_INIT verifies via MCU_PULSE
#define TP_FEAT_TIME_TX           (1u << 11) // TIME is followed by TIME_TX
#define TP_FEAT_HOST_TIMEOUT      (1u << 12) // USBNIC: SET_HOST_TIMEOUT
#define TP_HOST_TIMEOUT_MIN_MS    200u
#define TP_HOST_TIMEOUT_MAX_MS    60000u

// GET_INFO page 3+n: per-tip signal flags
#define TP_TIPSIG_PULSE     (1u << 0)
#define TP_TIPSIG_ON        (1u << 1)
#define TP_TIPSIG_PLAY      (1u << 2)
#define TP_TIPSIG_MCU_PULSE (1u << 3)
#define TP_TIPSIG_POWER     (1u << 4)

// GET_STATUS flags
#define TP_STATUS_INIT_RUNNING (1u << 0)

// Variant ids (GET_INFO page 0)
enum {
    TP_VARIANT_RP2040_ZERO        = 1,
    TP_VARIANT_DIGISPARK_ATTINY85 = 2,
};

// PULSE width/period unit
#define TP_PULSE_UNIT_US 100u

// ---- Little-endian helpers ------------------------------------------------
static inline uint16_t tp_get_u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t tp_get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void tp_put_u16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void tp_put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

#endif // TAPSTER_PROTO_H
