#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Flash a usbnic image (Linux; mounting the bootloader drive needs sudo).
#   tools/flash.sh                    newest out/ image for the running device's
#                                     board and app (or, in the bootloader, the chip)
#   tools/flash.sh out/file.uf2       this file
#   APP=probe BOARD=rp2040-zero tools/flash.sh
# A running usbnic device is found from this PC's addresses (the host side of
# its link: .2 of a UID-derived 10.200-249.x.0/30, or 192.168.7.2/24), or at
# $USBNIC_IP. It is asked for its board, then to reboot into its bootloader
# (POST /api/bootsel with the per-boot token). An image for another board is
# refused (FORCE=1 overrides). Otherwise put the board into its bootloader by
# hand.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
UF2=${1:-}
APP=${APP:-}
BOARD=${BOARD:-}
FORCE=${FORCE:-0}
PORT=rp2          # the only port so far; later: from boards/<board>/board.cmake

. "$ROOT/ports/$PORT/flash.sh"     # port_bootloader_present, port_wait_bootloader, port_chip, port_flash

json_str() { sed -n "s/.*\"$1\":\"\([^\"]*\)\".*/\1/p"; }

# board named in an image file name: usbnic-<app>-<board>-<version>.uf2
uf2_board() {
    for d in "$ROOT"/boards/*/; do
        b=$(basename "$d")
        case "$(basename "$1")" in *-"$b"-*) echo "$b"; return;; esac
    done
}

find_ips() {
    if [ -n "${USBNIC_IP:-}" ]; then echo "$USBNIC_IP"; return; fi
    ip -4 -o addr show 2>/dev/null |
        sed -n -e 's/.* inet \(10\.2[0-4][0-9]\.[0-9]*\)\.2\/30 .*/\1.1/p' \
               -e 's/.* inet 192\.168\.7\.2\/24 .*/192.168.7.1/p'
}

[ -n "$UF2" ] && [ -z "$BOARD" ] && BOARD=$(uf2_board "$UF2")
if ! port_bootloader_present; then
    IP=; dev_board=; dev_app=
    for ip in $(find_ips); do
        info=$(curl -s -m 3 "http://$ip/api/info" || true)
        b=$(echo "$info" | json_str board)
        [ -n "$b" ] || continue
        if [ -n "$IP" ] && [ -z "$BOARD" ]; then
            echo "several usbnic devices ($IP, $ip): set BOARD= or USBNIC_IP=" >&2; exit 1
        fi
        if [ -n "$IP" ] && [ "$b" = "$BOARD" ] && [ "$dev_board" = "$BOARD" ]; then
            echo "two $BOARD devices ($IP, $ip): set USBNIC_IP=" >&2; exit 1
        fi
        if [ -z "$BOARD" ] || [ "$b" = "$BOARD" ] || [ -z "$IP" ]; then
            IP=$ip; dev_board=$b
            dev_app=$(echo "$info" | sed -n 's/.*"app":{"name":"\([^"]*\)".*/\1/p')
        fi
    done
    if [ -n "$IP" ]; then
        if [ -n "$BOARD" ] && [ "$BOARD" != "$dev_board" ] && [ "$FORCE" != 1 ]; then
            echo "the device at $IP is a $dev_board, the image is for $BOARD: not flashing" \
                 "(FORCE=1 to override)" >&2
            exit 1
        fi
        BOARD=${BOARD:-$dev_board}
        APP=${APP:-$dev_app}
        # refuse a wrong file before the device leaves its firmware (the same
        # check as port_flash, which runs again once the drive is up)
        dev_chip=$(curl -s -m 3 "http://$IP/api/info" | json_str chip)
        if [ -n "$UF2" ] && [ -n "$dev_chip" ] && [ "$FORCE" != 1 ] && command -v port_check >/dev/null; then
            port_check "$UF2" "$dev_chip" || exit 1
        fi
        sess=$(curl -s -m 3 "http://$IP/api/session")
        token=$(echo "$sess" | json_str token)
        hdr=$(echo "$sess" | json_str token_header)
        echo "usbnic device at $IP ($dev_board, app ${dev_app:-?}): requesting bootloader"
        curl -s -m 3 -X POST -H "${hdr:-X-Probe-Token}: $token" --data x "http://$IP/api/bootsel" || true
        echo
    else
        echo "no usbnic device answering: put the board into its bootloader by hand" \
             "(RP2040/RP2350: hold BOOT, tap RESET)"
    fi
fi
APP=${APP:-probe}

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
