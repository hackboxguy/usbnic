/* SPDX-License-Identifier: Apache-2.0 */
/* Phase 0 placeholder TinyUSB configuration (no device classes yet). */
#ifndef TUSB_CONFIG_H
#define TUSB_CONFIG_H
#ifndef CFG_TUSB_MCU
#error CFG_TUSB_MCU must be defined
#endif
#define CFG_TUSB_OS          OPT_OS_PICO
#define CFG_TUD_ENABLED      1
#define CFG_TUD_ENDPOINT0_SIZE 64
#endif
