/* SPDX-License-Identifier: Apache-2.0 */
/* MCP2515 bit timing from the oscillator and the bit rate. Pure logic:
 * shared by the firmware and the unit tests. */
#ifndef CAN_TIMING_H
#define CAN_TIMING_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t cnf1, cnf2, cnf3;   /* register values */
    uint8_t brp;                /* baud rate prescaler as written (TQ = 2 (brp + 1) / f_osc) */
    uint8_t tq;                 /* time quanta per bit: 1 + prop + ps1 + ps2 */
    uint8_t prop, ps1, ps2, sjw;
    uint16_t sp_permille;       /* sample point, 875 = 87.5 % */
} can_timing_t;

/* Exact bit rates only (no rate error). Among the exact (BRP, TQ) splits
 * with 8..25 TQ it takes the sample point nearest 87.5 % (CiA 301 up to
 * 800 kbit/s), more TQ on a tie; SJW 1, one sample, PS2 programmed.
 * 16 MHz: 1 Mbit/s 8 TQ 75 % (00/92/01), 500k 16 TQ 87.5 % (00/BC/01),
 * 250k (01/BC/01), 125k (03/BC/01). false: no exact split exists. */
bool can_timing_mcp2515(uint32_t osc_hz, uint32_t bitrate, can_timing_t *t);

#endif
