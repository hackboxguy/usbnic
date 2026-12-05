#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Flash a usbnic image (Linux; mounting the bootloader drive needs sudo).
#   tools/flash.sh                    newest out/usbnic-$APP-<board>-*.uf2 for the attached chip
#   tools/flash.sh out/file.uf2       this file
#   APP=probe BOARD=rp2040-zero tools/flash.sh
# If usbnic firmware is answering at $USBNIC_IP (default 192.168.7.1), it is
# asked to reboot into its bootloader (POST /api/bootsel with the page's
# per-boot token). Otherwise put the board into its bootloader by hand.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
UF2=${1:-}
APP=${APP:-probe}
BOARD=${BOARD:-}
IP=${USBNIC_IP:-192.168.7.1}
TOKEN_HEADER=${USBNIC_TOKEN_HEADER:-X-Probe-Token}
PORT=rp2          # the only port so far; later: from boards/<board>/board.cmake

. "$ROOT/ports/$PORT/flash.sh"     # port_bootloader_present, port_wait_bootloader, port_chip, port_flash

if ! port_bootloader_present; then
    # token: GET /api/session (own HTTP server), else the page (phase 1 SSI)
    token=$(curl -s -m 3 "http://$IP/api/session" | sed -n 's/.*"token":"\([0-9a-f]*\)".*/\1/p')
    [ -n "$token" ] ||
        token=$(curl -s -m 3 "http://$IP/" | sed -n 's/.*data-token="\([0-9a-f]*\)".*/\1/p')
    if [ -n "$token" ]; then
        echo "usbnic device at $IP: requesting bootloader"
        curl -s -m 3 -X POST -H "$TOKEN_HEADER: $token" --data x "http://$IP/api/bootsel" || true
        echo
    else
        echo "no usbnic device at $IP: put the board into its bootloader by hand" \
             "(RP2040/RP2350: hold BOOT, tap RESET)"
    fi
fi

port_wait_bootloader
CHIP=$(port_chip)
if [ -z "$UF2" ]; then
    if [ -z "$BOARD" ]; then
        boards=$(grep -l "USBNIC_BOARD_CHIP[[:space:]]*$CHIP)" "$ROOT"/boards/*/board.cmake |
                 xargs -n1 dirname | xargs -n1 basename)
        [ "$(echo "$boards" | wc -l)" -eq 1 ] ||
            { echo "several boards use $CHIP ($(echo $boards)): set BOARD=" >&2; exit 1; }
        BOARD=$boards
    fi
    UF2=$(ls -t "$ROOT"/out/usbnic-"$APP"-"$BOARD"-*.uf2 2>/dev/null | head -1)
    [ -n "$UF2" ] || { echo "no out/usbnic-$APP-$BOARD-*.uf2: run make APP=$APP BOARD=$BOARD" >&2; exit 1; }
fi
[ -f "$UF2" ] || { echo "no such file: $UF2" >&2; exit 1; }
port_flash "$UF2" "$CHIP"
