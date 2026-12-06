# SPDX-License-Identifier: Apache-2.0
# RP2350 CAN board: RP2350A, 4 MB flash (P25Q32SH), an MCP2515-compatible
# CAN controller (XL2515, 16 MHz crystal) on SPI1 and a CAN transceiver,
# plain green LED on GP25. Pin facts are confirmed electrically at bring-up.
set(USBNIC_BOARD_PORT      rp2)
set(USBNIC_BOARD_CHIP      rp2350)
set(USBNIC_BOARD_SDK_BOARD pico2)
set(USBNIC_BOARD_RAM_KB    520)
set(USBNIC_BOARD_FLASH_KB  4096)
set(USBNIC_BOARD_CAPS      PIO SPI CAN MCP2515)
