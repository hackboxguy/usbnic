# Windows notes

What it took to get a USB-NCM device working on Windows 10/11 without a driver package or admin rights, and the evidence behind each decision. Measurements come from the prototype on a Windows 11 home PC and a managed Windows 11 work PC with endpoint security and a corporate VPN client (2026-12-04/05), on RP2040 and RP2350.

## 1. Driver binding: MS OS 2.0 `WINNCM`

Windows does not bind `UsbNcm.sys` from the CDC-NCM class codes alone. The device reports `bcdUSB` 2.01 and a BOS descriptor with an MS OS 2.0 descriptor set (vendor request 1, `wIndex` 7). That set gives function 0 the compatible ID `WINNCM` and a `DeviceInterfaceGUIDs` property. Windows then matches `USB\MS_COMP_WINNCM` to the in-box driver. No INF, no prompt, no admin.

## 2. NTB parameters: `wNdpOutDivisor` must not be 1

With TinyUSB's stock parameter block, Windows read every descriptor, sent `GetNtbParameters`, got the answer, and then did nothing: no `SetInterface(alt 1)`, then suspend. Device Manager showed Code 10, status `0xC0000483` (`STATUS_DEVICE_HARDWARE_ERROR`), Kernel-PnP event 411. The device cannot see which field was rejected.

The flight recorder (§6) made the sequence visible. Cycling parameter profiles found the cause: `UsbNcm.sys` 10.0.26100.9818 rejects `wNdpOutDivisor = 1` and accepts 4. Both PCs accepted `3020 / div 4 / 6 datagrams` at once.

The firmware keeps this as a safety net: if no `SetInterface(alt 1)` follows `GetNtbParameters` within 2.5 s, it re-enumerates with the next profile (P0 `3020/div4/dg6`, P1 `3200/div4/dg0`). `/api/info` → `ncm_profile` shows the active one.

## 3. Class requests the spec makes mandatory

TinyUSB 0.18's NCM driver stalls several requests the NCM 1.0 spec requires (`SetEthernetPacketFilter`, `SetNtbInputSize`, …). The patched driver answers every NCM/ECM class request in spec table 6-2 and honours `SetNtbInputSize` when it builds IN NTBs. `tools/ncm_ctrl_test.c` sends them all from Linux (libusb) and prints the answers.

## 4. Carrier after re-attach

The "network connected" notification must be sent again on every `SetInterface(alt 1)`. Otherwise the link stays down after the host driver detaches and re-attaches, for example after resume.

## 5. DNS: answer own names, REFUSED for the rest

Windows sends DNS queries to every adapter that has a DNS server, including this one. The managed PC sent about 860 foreign lookups in five minutes: general internet names, `wpad.*`, directory-service SRV records and internal company names. The device:

- answers A for `<host>.usb`, `<host>.local` and `<app>.usb`;
- answers **REFUSED** for everything else. NXDOMAIN would be cached as "does not exist" and could shadow a real name; REFUSED makes Windows ask its other DNS servers. The device never forwards and never recurses;
- answers `<host>.local` over unicast DNS too. Windows asks unicast DNS first, and an error answer there delayed the mDNS fallback by several seconds.

DHCP offers Windows no router, so the default route never changes. (Only clients whose DHCP vendor class starts with `android-dhcp` get one; Windows sends `MSFT 5.0`. See [android-notes.md](android-notes.md).) On the managed PC the corporate VPN client reported "reconnecting" on plug-in and on unplug, then recovered by itself. A plain USB-Ethernet adapter does the same, so this is the VPN client reacting to any new adapter, not to this device.

## 6. Flight recorder

On a PC where the network never comes up there is no way to read the log. The device therefore stores log snapshots in flash (one slot per boot, four boots kept), with every SETUP packet, bus reset, suspend and stall captured in the USB ISR. After the failing session, plug the device into a working PC and read `/api/bb1.txt` (the previous boot). This is how §2 was found.

Flash writes disable interrupts for 100–250 ms, which would break enumeration. Snapshots are only written after 700 ms without SETUP packets, never while HTTP data is moving, and at most 24 times per boot.

## 7. Throughput

Bulk IN (device to host) is the limit: about 8.6 packets of 64 B per ms on full speed. Two things mattered:

- **Never drop a TX frame on a timeout.** Dropping after 50 ms cost a TCP retransmission (~3 s) per drop. A 256 KB download took 3.3 s and failed on the managed PC. The TX path now spins in `tud_task()` for up to 5 ms, then queues (24 slots). Draining only from the main loop halved throughput, so the bounded spin stays.
- **USB IRQ code in RAM** on RP2040 (`PICO_RP2040_USB_FAST_IRQ=1`). Flash-cache misses in the IRQ path halved bulk-IN speed.
- **Keep spinning while frames are queued.** Until phase 2 the TX path spun only while its queue was empty. One 5 ms hiccup during a long download (the page polling `/api/info` once a second was enough) put a frame into the queue, and from then on every frame went through the queue, drained only from the main loop at ~300 KB/s. TCP kept the queue from ever emptying, so the rest of the download stayed slow. The spin now drains the queue first (order kept), then sends, for up to 5 ms, and only then queues. `/api/info` → `txq_spills` counts frames that still had to be queued.

Measured with 4 MB transfers in the browser page:

| PC | Board | Download | Upload (2 ms/KB simulated device work) |
|---|---|---|---|
| home | RP2040 | 570 KiB/s | 500 KB/s |
| managed | RP2040 | 500–506 KiB/s | 500 KB/s |
| home | RP2350 | 705 KiB/s | 500 KB/s |
| managed | RP2350 | 588 KiB/s | 500 KB/s |

## 8. Browser security

Chrome and Edge treat `http://<device address>/` and `http://<host>.local/` as non-secure origins. Protection is the per-boot token plus the Host/Origin checks (architecture.md, "HTTP and security"). In the CSRF self-test on both PCs, a simple cross-origin POST was rejected by the device (403), and a cross-origin POST with the token header failed at the preflight. The device never saw it.

## 9. Proxy

A system proxy (PAC/WPAD) could send browser traffic for the device to a proxy server. The page shows a per-boot nonce that is also in `/api/info`. If the two match, the page came straight from the device. Both PCs matched.

## 10. Phase 2 results (probe image 0.0.0-g5378050c)

The renamed device (strings `usbnic`, `usbnic probe`, per-device `/30`, MS OS 2.0 set without the GUID property), both boards:

| PC | Board | Result |
|---|---|---|
| home | RP2040, RP2350 | pass: page at `probe.usb`, download, upload, CSRF self-test (per owner) |
| managed (endpoint security, a corporate VPN client) | RP2040 | pass: USB Composite Device OK, network function class Net, driver `UsbNcm.sys`, adapter Up; no default route through the dongle; `probe.usb` → the device, an unknown name → REFUSED, `probe-xxxx.local` resolves; page, download, upload, CSRF self-test pass (per owner) |
| managed | RP2350 | pass: page, download, upload, CSRF self-test (per owner) |

T-items the checklist's PowerShell block could not reach in this run (it selected the adapter by a description that no longer matched; fixed since) are recorded as "per owner: pass".

**First plug takes about 30 s.** On each PC the first plug of each dongle took about 30 s from yellow to green; every replug was immediate. Windows sets the device up once when it sees new identity data: here the changed strings, `bcdDevice` and MS OS 2.0 set. Open question: whether a new `bcdDevice` alone triggers it again. Since phase 2b `bcdDevice` no longer follows the firmware version: it is fixed per USB layout (`0x0100`), so a firmware update keeps the identity Windows has seen.

