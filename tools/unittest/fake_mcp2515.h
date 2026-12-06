/* SPDX-License-Identifier: Apache-2.0 */
/* A register model of the MCP2515 for the driver's unit test: the SPI
 * instructions the driver uses, both receive buffers with rollover and
 * overflow flags, three transmit buffers sent by TXP priority (then the
 * higher buffer number), mode changes, loopback, ABAT. Written from the
 * data sheet, independently of the driver's own encoding. */
#ifndef FAKE_MCP2515_H
#define FAKE_MCP2515_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "can_frame.h"

#define FAKE_SENT_MAX 4096

typedef struct fake_mcp {
    uint8_t reg[128];
    bool absent;                         /* no chip: MISO reads 0xFF */
    can_frame_t sent[FAKE_SENT_MAX];
    int nsent;
    unsigned xfers;
    /* called at the start of every transaction (a frame may arrive or
     * leave between any two SPI transactions) */
    void (*on_xfer)(struct fake_mcp *f);
    void *user;
} fake_mcp_t;

void fake_init(fake_mcp_t *f);
void fake_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t n);
void fake_delay(void *ctx, uint32_t us);
/* a frame from the bus: false if it was lost (overflow, or not receiving) */
bool fake_inject(fake_mcp_t *f, const can_frame_t *fr);
/* the controller wins arbitration once: sends its highest-priority pending
 * buffer (normal or loopback mode). false: nothing pending or not sending */
bool fake_send_one(fake_mcp_t *f);
unsigned fake_mode(fake_mcp_t *f);

#endif
