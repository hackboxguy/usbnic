# SPDX-License-Identifier: Apache-2.0
# shellcheck shell=sh
#
# rp2 flashing, sourced by tools/flash.sh. The UF2 bootloader drive is
# labelled RPI-RP2 (RP2040) or RP2350 (RP2350); INFO_UF2.TXT names the chip.

_rp2_dev() { sudo blkid -L RPI-RP2 2>/dev/null || sudo blkid -L RP2350 2>/dev/null || true; }

port_bootloader_present() { [ -n "$(_rp2_dev)" ]; }

# waits for the bootloader drive and mounts it (sets DEV, MNT; unmounts on exit)
port_wait_bootloader() {
    DEV=""
    for _i in $(seq 1 100); do DEV=$(_rp2_dev); [ -n "$DEV" ] && break; sleep 0.2; done
    [ -n "$DEV" ] || { echo "no RPI-RP2 / RP2350 bootloader drive found" >&2; exit 1; }
    MNT=$(mktemp -d)
    trap 'sudo umount "$MNT" 2>/dev/null || true; rmdir "$MNT"' EXIT
    sudo mount "$DEV" "$MNT"
}

# prints rp2040 or rp2350 (after port_wait_bootloader)
port_chip() {
    if grep -q "RP2350" "$MNT/INFO_UF2.TXT" 2>/dev/null; then echo rp2350; else echo rp2040; fi
}

# UF2 family IDs present in a file (word at offset 28 of each 512-byte block)
_rp2_families() {
    od -An -v -t x4 -j 28 -w512 "$1" | awk '{print $1}' | sort -u
}

port_flash() {        # $1 = uf2, $2 = chip (after port_wait_bootloader)
    case "$2" in
        rp2040)
            _rp2_families "$1" | grep -qx e48bff56 ||
                { echo "refusing: $1 has no UF2 blocks for rp2040 (family e48bff56)" >&2; exit 1; } ;;
        rp2350)
            # out/ holds install UF2s: partition table + slot A, all "absolute"
            # blocks (tools/fwtool.py). A plain SDK UF2 (rp2350-arm-s) would go
            # into whichever A/B slot the boot ROM picks, and one built before
            # the A/B layout crashes there (it reads flash past its partition).
            if [ "$(_rp2_families "$1")" != e48bff57 ] && [ "${FORCE:-0}" != 1 ]; then
                echo "refusing: $1 is not an RP2350 install UF2 (only \"absolute\" blocks:" \
                     "partition table + slot A). FORCE=1 drops it anyway." >&2
                exit 1
            fi ;;
    esac
    echo "board: $2 ($(sed -n 's/^Model: //p' "$MNT/INFO_UF2.TXT" 2>/dev/null))"
    echo "flashing $1 -> $DEV"
    sudo cp "$1" "$MNT/"
    sync
    echo "done; the board reboots into the new firmware"
}
