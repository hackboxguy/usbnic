/* SPDX-License-Identifier: MIT */
/*
 * usbnic: recv_validate_datagram() from TinyUSB 0.18.0
 * src/class/net/ncm_device.c, moved to its own file so the unit tests
 * compile the same code as the firmware. Changes, all marked USBNIC:
 *  - takes a byte buffer + limit instead of the driver's recv_ntb_t,
 *  - the NDP must fit inside the transfer (wNdpIndex + wLength <= len),
 *  - the datagram walk is bounded by the NDP length (the terminating 0/0
 *    entry is already required to be the last one),
 *  - minimum NDP position is sizeof(nth16_t), not sizeof(pointer),
 *  - debug logging removed.
 */
/*
 * The MIT License (MIT)
 *
 * Copyright (c) 2019 Ha Thach (tinyusb.org)
 * Copyright (c) 2024 Hardy Griech
 * Copyright (c) 2020 Jacob Berg Potter
 * Copyright (c) 2020 Peter Lawrence
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */
#include "ntb_validate.h"

#include "class/net/ncm.h"

bool ncm_ntb_validate(const uint8_t *ntb, uint32_t len, uint32_t max_block) {
  const nth16_t *nth16 = (const nth16_t *) ntb;

  // USBNIC: the header fields below are read before the min-length check in
  // the original; check first so a short transfer is never over-read.
  if (len < sizeof(nth16_t) + sizeof(ndp16_t) + 2 * sizeof(ndp16_datagram_t)) {
    return false;
  }

  // check header
  if (nth16->wHeaderLength != sizeof(nth16_t)) {
    return false;
  }
  if (nth16->dwSignature != NTH16_SIGNATURE) {
    return false;
  }
  if (nth16->wBlockLength > len) {
    return false;
  }
  if (nth16->wBlockLength > max_block) {
    return false;
  }
  // USBNIC: sizeof(nth16_t), the original had sizeof(nth16) (a pointer)
  if (nth16->wNdpIndex < sizeof(nth16_t) || nth16->wNdpIndex > len - (sizeof(ndp16_t) + 2 * sizeof(ndp16_datagram_t))) {
    return false;
  }

  // check (first) NDP(16)
  const ndp16_t *ndp16 = (const ndp16_t *) (ntb + nth16->wNdpIndex);

  if (ndp16->wLength < sizeof(ndp16_t) + 2 * sizeof(ndp16_datagram_t)) {
    return false;
  }
  // USBNIC: the whole NDP must lie inside the transfer
  if ((uint32_t) nth16->wNdpIndex + ndp16->wLength > len) {
    return false;
  }
  if (ndp16->dwSignature != NDP16_SIGNATURE_NCM0 && ndp16->dwSignature != NDP16_SIGNATURE_NCM1) {
    return false;
  }
  if (ndp16->wNextNdpIndex != 0) {
    return false;
  }

  const ndp16_datagram_t *ndp16_datagram = (const ndp16_datagram_t *) (ntb + nth16->wNdpIndex + sizeof(ndp16_t));
  int ndx = 0;
  uint16_t max_ndx = (uint16_t) ((ndp16->wLength - sizeof(ndp16_t)) / sizeof(ndp16_datagram_t));

  if (ndp16_datagram[max_ndx - 1].wDatagramIndex != 0 || ndp16_datagram[max_ndx - 1].wDatagramLength != 0) {
    return false;
  }
  // USBNIC: bounded by max_ndx (entry max_ndx-1 is the 0/0 terminator)
  while (ndx < max_ndx - 1 && ndp16_datagram[ndx].wDatagramIndex != 0 && ndp16_datagram[ndx].wDatagramLength != 0) {
    if (ndp16_datagram[ndx].wDatagramIndex > len) {
      return false;
    }
    if ((uint32_t) ndp16_datagram[ndx].wDatagramIndex + ndp16_datagram[ndx].wDatagramLength > len) {
      return false;
    }
    ++ndx;
  }

  // -> ntb contains a valid packet structure
  return true;
}
