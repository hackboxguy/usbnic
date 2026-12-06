// SPDX-License-Identifier: Apache-2.0
// From the tapster project (firmware/common/hal.h, the owner's own code),
// brought into usbnic under Apache-2.0 (plan section 8, phase 2b).
//
//
// Hardware abstraction for the portable core (tapster_core.c), which only
// talks to the hardware through these. In usbnic: tapster.c, on usbnic/port.h;
// in the unit test: a fake with simulated time.

#ifndef TAPSTER_HAL_H
#define TAPSTER_HAL_H

#include <stdbool.h>
#include <stdint.h>

// Boards may place interrupt-path code in RAM (e.g. RP2040 XIP flash cache
// misses add ~100 us to the first edge otherwise).
#ifdef TAPSTER_USBNIC
#include "usbnic/port.h"
#define TP_RAMFUNC(name) USBNIC_RAMFUNC(name)
#endif
#ifndef TP_RAMFUNC
#define TP_RAMFUNC(name) name
#endif

// Free-running microsecond clock.
uint64_t tapster_hal_now_us(void);

// Push-pull outputs (PULSE, PROBE): set every pin in `mask` to its bit in
// `values`, all in the same instant.
void tapster_hal_pins_write(uint32_t mask, uint32_t values);

// Button-style (open-drain) output: pressed = driven low, released = Hi-Z.
void tapster_hal_pin_button(int pin, bool pressed);

// Digital input (MCU_PULSE readback).
bool tapster_hal_pin_read(int pin);

// One-shot timer: call tapster_core_timer_fire() from interrupt context at (or as
// soon as possible after) `at_us`. Re-arming replaces the previous target.
void tapster_hal_timer_arm(uint64_t at_us);
void tapster_hal_timer_cancel(void);

// Interrupt masking for data shared with tapster_core_timer_fire().
uint32_t tapster_hal_irq_save(void);
void tapster_hal_irq_restore(uint32_t state);

// Reboot into the USB bootloader (does not return).
void tapster_hal_reboot_bootloader(void);

// USBNIC: may the BOOTLOADER command start now? false: it answers TP_BUSY
// and does nothing (usbnic: during a firmware update and while a new image
// is on trial, when the reboot could never happen).
bool tapster_hal_bootloader_allowed(void);

#endif // TAPSTER_HAL_H
