/* SPDX-License-Identifier: Apache-2.0 */
/* rp2 port: SPI master (usbnic/port.h), linked for apps with
 * USBNIC_APP_PORT_FEATURES SPI. */
#include "usbnic/port.h"

#include "hardware/gpio.h"
#include "hardware/spi.h"

static struct { bool on; uint8_t pins[3]; } spis[2];

/* RP2040/RP2350 pin muxing: GPIO n is on SPI ((n >> 3) & 1); n % 4 is
 * RX (0), CSn (1), SCK (2) or TX (3) */
static bool spi_pin(unsigned bus, unsigned pin, unsigned role) {
    return pin < NUM_BANK0_GPIOS && ((pin >> 3) & 1) == bus && pin % 4 == role;
}

bool port_spi_init(unsigned bus, uint32_t hz, unsigned sck, unsigned mosi, unsigned miso) {
    if (bus > 1 || !spi_pin(bus, sck, 2) || !spi_pin(bus, mosi, 3) || !spi_pin(bus, miso, 0)) return false;
    spi_inst_t *spi = bus ? spi1 : spi0;
    spi_init(spi, hz);
    spi_set_format(spi, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    gpio_set_function(sck, GPIO_FUNC_SPI);
    gpio_set_function(mosi, GPIO_FUNC_SPI);
    gpio_set_function(miso, GPIO_FUNC_SPI);
    spis[bus].on = true;
    spis[bus].pins[0] = (uint8_t)sck;
    spis[bus].pins[1] = (uint8_t)mosi;
    spis[bus].pins[2] = (uint8_t)miso;
    return true;
}

void port_spi_xfer(unsigned bus, const uint8_t *tx, uint8_t *rx, size_t n) {
    if (bus > 1 || !spis[bus].on || !n) return;
    spi_inst_t *spi = bus ? spi1 : spi0;
    if (tx && rx) spi_write_read_blocking(spi, tx, rx, n);
    else if (tx) spi_write_blocking(spi, tx, n);
    else if (rx) spi_read_blocking(spi, 0, rx, n);
}

void port_spi_deinit(unsigned bus) {
    if (bus > 1 || !spis[bus].on) return;
    spi_deinit(bus ? spi1 : spi0);
    for (int i = 0; i < 3; i++) port_pin_input(spis[bus].pins[i]);
    spis[bus].on = false;
}

