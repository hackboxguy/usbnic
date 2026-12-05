# Android notes

A usbnic device also works on an Android phone with USB-C (USB host mode, Android's in-kernel `cdc_ncm` driver), with one limitation:

> **The page is reachable only with Wi-Fi and mobile data switched off.**

## What it took

Tested on one phone (vendor image, DHCP vendor class `android-dhcp-17`) with the probe app, 2026-12-05. The flight recorder (`/api/bb1.txt`, read afterwards on a Linux PC) showed each step.

1. **Host-side MAC address.** With a locally administered host-side MAC (`02:…`), Linux usbnet names a point-to-point adapter `usb0` instead of `eth0`. Android's Ethernet service manages only interfaces that match its configured pattern: `eth\d+` on Android 13/14, and on some vendor images later. The phone never asked for an address. The host-side MAC now has the locally-administered bit clear (`00:…`). Then the LED turned green, the phone took a lease and showed an Ethernet adapter. The device-side MAC stays locally administered and distinct.
2. **Router option, Android only.** With a lease but no default route, Android does not treat the link as a usable network: it sent no DNS query and no HTTP request at all. The DHCP server now adds the router option (the device itself) when the request's vendor class (option 60) starts with `android-dhcp`. Windows (`MSFT 5.0`), Linux and every other client still get no router, so their default route is never touched. `hosttest.py` checks this rule.
3. **Validation fails, so Wi-Fi/mobile stay default.** With the route, Android validates the network: within 30 s it sent dozens of lookups for its connectivity-check hosts (`connectivitycheck.gstatic.com`, `www.google.com`, and the same names with the DHCP domain `.usb` appended). The device answers all of them REFUSED and forwards nothing (lwIP is built without IP forwarding). Android marks the network as having no internet and keeps Wi-Fi or mobile data as the default network, so the browser cannot reach the device (then still at `http://192.168.7.1/`). With both switched off, the page opens and the download, upload and CSRF self-tests pass (the CSRF self-test is now on the system page, `/system`).

The device deliberately does **not** fake Android's connectivity check to work around the limitation: answering it would make Android route the phone's internet traffic into a dongle that cannot forward it.

## How to test

1. Switch off Wi-Fi and mobile data.
2. Plug in the dongle; wait for the LED to turn green (lease given).
3. Open `http://<device address>/` in Chrome: the phone's Ethernet address (Settings → Network → Ethernet, `10.2xx.yyy.2`) with `.1` at the end. `.usb` and `.local` names depend on the Android version.
4. If it fails, plug the dongle into a Linux PC afterwards and save `http://probe.usb/api/bb1.txt` (or the device address, see `ip -4 addr`). Look for `dhcp: type 1 … vendor "android-dhcp-…"`; if it is missing, the phone never managed the adapter.

## Phase 2 result (probe image 0.0.0-g5378050c)

Both boards (RP2040, RP2350) on the owner's Android phone, Wi-Fi and mobile data off: page, download, upload and CSRF self-test pass (per owner). The per-device `/30` with the device's own `.1` as router works there.

