<!-- SPDX-License-Identifier: Apache-2.0 -->
# tapster app: bench results

Results for the `tapster` app (plan §8, phase 2b) on the bench: an RP2040-Zero dongle, a modified
auto-clicker as the touch tip (powered), a touch panel, and a Raspberry Pi as the host, with the
interim level-converter wiring (see the wiring note in `architecture.md`). Image `0.0.0-g205936a7`.
The baselines are the original tapster firmware 0.2.0 on the same bench.

## HID (tapster host tool), against 0.2.0

| Item | usbnic tapster | 0.2.0 baseline |
|---|---|---|
| `info` | same as 0.2.0 apart from the build | |
| `init` from OFF | armed (verified) | armed (verified) |
| 10 × 50 ms every 1000 ms | widths 50.003–50.004 ms, intervals 999.995–1000.000 ms | 50.003–50.005 ms |
| 50 × 20 ms every 100 ms | widths 20.003–20.004 ms, intervals 99.999–100.001 ms | 20.003–20.004 ms |
| clock sync × 10 | all succeed, spread 11.3–30.3 µs, round trip 2.14–2.97 ms | spread 10–30 µs |
| drift | +19.67 ppm (host just booted, NTP still slewing) | +23 to +33 ppm |
| latency, 100 × 50 ms | 100/100 matched; tip down to touch: min 30.05, median 34.25, p95 38.23, max 38.78 ms | 30.1 / 34.7 / 37.8 / 38.7 ms |
| endless train, abort | stops | stops |
| max press | released at 10 s | released at 10 s |

## Web actions (HTTP API from the host, touches counted on the panel's input device)

| Step | Result |
|---|---|
| `tapster.arm` | "armed (readback toggling)"; armed and alive; no stray touches during or after |
| `tapster.tap` 50 ms | one touch each time; measured width 50.003–50.004 ms |
| `tapster.repeat` 20 × 40 ms / 200 ms | 20 touches |
| `tapster.repeat` 100 × 50 ms / 200 ms | 100 of 100 touches; last width 50.003 ms |
| endless 40 ms / 200 ms | owner `web`; a second start 409; cancel 200, pulse line low right after, no touches after cancel |
| endless with `max_s=5` | stopped by itself at 5.2 s: "stopped at the 5 s limit for endless trains" |
| `tapster.disarm` | "disarmed (tip stopped)"; not armed, not alive. Again: "the tip was not playing: nothing pressed" |
| pins | safe at every read |

Finding from this run: after a disarm, `tapster.tap` still reported PASS for a pulse that touched
nothing (the clicker was off). Web taps are now refused with 409 `tip not armed` unless the
readback shows the tip playing (`unarmed=1` overrides).

## Pulse line level

With the tip powered and armed, a high pulse line reads `out` 1, `level` 0. This is the wiring, not a
fault: the converter's body diode feeds the clicker's input transistor, which clamps the line near
0.7 V, so the pad sits at about 1.3–1.5 V (to be confirmed with a meter).

## Image 5b2d483 (not-armed refusal, stepped recorder writes)

Same bench, tip powered.

| Item | Result |
|---|---|
| Reflash through `POST /api/bootsel` with the tip armed | after boot: not armed, not alive. `/api/bb1.txt` ends with "tapster: before reboot (read back): pulse driven 0, on released, play released, probe driven 0" and "boot: rebooting to the bootloader": the tip was switched off before the bootloader |
| `tapster.tap` on a tip that is not playing | 409 "tip not armed (readback idle): arm it, or unarmed=1"; no touch |
| `tapster.arm` | "armed (readback toggling)"; no stray touches |
| `tapster.tap` 50 ms | one touch, 50.004 ms |
| `tapster.repeat` 100 × 50 ms / 200 ms | 100 of 100 touches |
| endless train, cancel | no touches after cancel |
| endless train, `max_s=5` | stopped by itself at 5.2 s |
| `tapster.disarm` | "disarmed (tip stopped)" |
| Main loop, 138 s after boot with the planned recorder writes (5) | longest pass 36.2 ms (recorder 36.2 ms), USB event latency max 34.2 ms; before the change: 156.8 ms and 86 ms |
| Alive on an armed, idle tip | 1 on 70 of 70 one-second samples |

The hosttest run on the armed tip with this image did not complete: a hosttest defect (a helper
shadowed by a variable) crashed it after it had started a HID endless train, which kept tapping
until it was aborted by hand. Fixed in the next round: the name clash, a lint step in `make test`
that catches it, every pulse test released in `try`/`finally`, and a release (job cancel, HID ABORT,
check) at the end of every run, also on Ctrl-C and SIGTERM. On an armed tip, hosttest now taps
only with `--live-tip`, after printing what it will do.

## Regression with the real tip, image 5b2d483 (tapster host tool)

| Item | Result |
|---|---|
| `init` from OFF, and again while armed | armed; stays armed |
| 10 × 50 ms every 1000 ms | widths 50.003–50.005 ms, intervals 999.999–1000.001 ms |
| 50 × 20 ms every 100 ms | widths 20.003–20.005 ms |
| clock sync × 10 | 8 within 9.2–31 µs; two single readings of 39.6 and 53.9 µs |
| drift | +27.13 ppm |
| latency, 100 × 50 ms | 100/100; 30.02 / 34.37 / 37.65 / 38.52 ms (min / median / p95 / max) |
| abort, max press | pass |
| main loop over ~4 minutes | longest pass 38.4 ms (recorder 37.8 ms), USB event latency max 10.6 ms |

All match 0.2.0.

**Link loss with the tip powered:** de-authorising the USB device during an endless web train
stopped the tapping; one touch came 29 ms later (a pulse already under way); the job ended "USB
link down".

**Windows:** the composite device works on the home PC and on the managed work PC (page, arm,
single and repeated taps).

## HID host keep-alive (protocol 0.2)

A tool that sets `SET_HOST_TIMEOUT` and then dies (killed, crashed, host asleep without a USB
suspend) cannot leave the tip tapping: the device aborts endless trains and held lines once no
HID report has arrived for the timeout. Any HID OUT report restarts the timer, from any program:
a second tool instance that polls the status keeps a dead tool's train alive (accepted: simple).
On Linux, USB autosuspend of the quiet device would also stop open-ended activity (through the
suspend path); hosttest holds autosuspend off while it tests the timeout and checks that the
release came with reason `HOST_TIMEOUT`.

Checked with the tapster host tool of the same protocol (tapster 7010d11) against the usbnic
image, pulse line only (no tip): `tapsterctl --host-timeout=500 tap -n 0`, then `kill -9` of the
tool: the device released the train by itself 0.55 s later (`app.host_timeouts` counted it). With
Ctrl-C instead, the tool stopped the train and set the timeout back to 0 (no expiry). hosttest:
released 0.337 s after the last report with a 300 ms timeout; kept running for 1.5 s with a report
every 100 ms.

### With the real tip (image 79e66b6, tapster host tool 7010d11 and 000701e)

All pass, with no difference from the tapster firmware's own core.

| Item | Result |
|---|---|
| `info` | protocol 0.2, `host-timeout` feature |
| keep-alive off (`--host-timeout=0`), endless train | the old behaviour: still running after 3 s; abort stops it |
| on (2000 ms), tool alive for 25 s | still running; 84 touches (about 83 expected at 300 ms); Ctrl-C: the tool stops the train, exit 0, timeout back to 0, no expiry counted |
| `kill -9` of the tool during an endless train | released 1.52 s after the kill (2 s after the last keep-alive), expiry counted, no touches afterwards |
| `kill -9` during `level pulse 1` | released 1.43 s after the kill, pulse line out 1 → 0, expiry counted |
| held PLAY | released at the 10 s max press; the tool reports "released by the device: max press" and exits 2; the clicker kept playing |
| regression | 50 ms widths 50.003–50.005 ms, intervals 999.999–1000.001 ms; sync × 10 spread 3.8–32.1 µs; latency 100/100, 30.21 / 34.70 / 37.65 / 38.32 ms |

**Rule for HID clients:** the timeout outlives the client that set it (a killed tool leaves it on,
by design). A client that wants run-until-abort must switch it off first (`SET_HOST_TIMEOUT 0`).
The tapster host tool did not at first: after a killed run, a later run-until-abort train was
released after 2 s; fixed in 000701e. hosttest switches it off before its HID trains.

## Bench hosttest after the fix

With the fixed script on the bench (image 0.0.0-g5b2d4834, tip powered and armed):

- Default run: the pulse tests are skipped with a message, no touch, 89/89, ends with the tip released.
- `--live-tip`: prints its plan, then taps on purpose; 98/98 (tap 30.003 ms, 5 x 20.003 ms, endless train stopped by its limit at 1.04 s, busy answers in both directions, HID abort), ends with the tip released.

## Redesigned page (image 9d1d9b8)

With the slider page (tip switch, width, tap, repeat with rate and duration) on the bench dongle:
hosttest on the Pi 112/112; arm, a 50 ms tap (one touch, 50.003 ms) and disarm through the API pass.
The owner used the page from a Windows browser, through a reverse proxy on the Pi, against the real
tip: it works, no change requests.

## Status

Phase 2b is closed. Link loss with the tip powered, the managed work PC and a clean bench hosttest
run are recorded above. Possible follow-up (the owner's call): a held-lines mask in GET_STATUS, so
a host tool can see that the device released a held line even if the SAFETY event was lost.

## Recorder writes and HID clients (soft hold-off)

A flight-recorder write is a 4 KB sector erase with interrupts off, about 37 ms on the RP2040. On
the rig, 3 of 12.8k USB events of a HID client that drives the tip directly were delayed up to
35 ms by one. The edge stamps were right (they are taken on the device); this is about report
latency, not results.

The app was already busy (no flash writes at all) while the tip is driven and for 1 s after any HID
report. On top of that it now sets `usbnic_set_quiet_wanted()` while an OUT report came in the last
2 s, the tip was active in the last 2 s, or the keep-alive is set. The second condition came from
the rig: a client that starts TIP_INIT or a slow train sends nothing until the done event, so the
2 s after its last report ran out while the tip was busy, and a due write landed the moment the
activity ended, while the client was reading the event (one USB event over 10 ms). Recorder writes then wait. After 5 minutes of waiting, one write goes
ahead, but only when `tapster_core_quiet_break_ok()` agrees: no line driven or held, no job (an edge
due, or a pulse accepted but not yet started), no TIP_INIT, disarm or reboot, and 20 ms since the
last OUT report. Then the hold resumes. The busy rule is unchanged and has no cap: a running job,
an endless train included, and a held level keep the recorder off for as long as they last.
Being armed is not a reason: an armed tip idles for hours.

`/api/info`: `app.quiet`, and `rec_quiet` (`wanted`, `held`, `deferred`, `forced`).
