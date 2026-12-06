#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Cut a usbnic device's power at a chosen moment of a .fw update and check
that it comes back bootable with a final update record (standard library
only). The power goes through a switchable USB power adapter with an HTTP
on/off (Tasmota firmware: GET /cm?cmnd=Power%20On / Power%20Off).

  powercut.py --ip DEV --switch http://SWITCH A.fw B.fw --cut CUT [CUT ...] [--repeat N]

Each run updates the device with whichever of the two files differs (app or
version) from what it runs, so the runs alternate. CUT:

  none        no cut: a normal update, must end "updated"
  upload:F    when F (0..1) of the file has been sent
  resp:MS     MS ms after the upload's answer (the reset comes ~0.5 s after it)
  trial:MS    MS ms after the answer, nothing sent to the device (on trial)
  buy:MS      the new image is up (found by ping, so no good start yet); then
              its good-start request is sent and the power cut MS ms after it.
              Negative MS sends the off command first and the request -MS ms
              later: the switch takes 50-400 ms, so a sweep over about
              -150..+50 lands cuts before, inside and after the buy.

The power stays off --off-s seconds (3), then the device must answer with
uptime and reset reason of a fresh power-on. A device not back in 45 s is
power-cycled once more (after --host-reset CMD, if given: some host USB
controllers stop enumerating after many cuts); still not back, it stops
(exit 2): the BOOT button is needed.

One line per run: the cut, ok/BAD, NEW (the new image runs, "updated") or
OLD (the old one, unchanged or "reverted"/"failed"), the slots, the record
and whether the boot after the cut wrote it. Exit 1 if any run was BAD.
Addresses come from the command line (or USBNIC_SWITCH), never from files.
"""
import argparse
import json
import os
import socket
import subprocess
import sys
import threading
import time
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fwupdate as fu  # noqa: E402

FINAL = ("updated", "reverted", "failed")


class Stop(Exception):
    pass


def power(switch, on, tries=4):
    url = f"{switch}/cm?cmnd=Power%20{'On' if on else 'Off'}"
    for _ in range(tries):
        try:
            with urllib.request.urlopen(url, timeout=8) as r:
                if json.loads(r.read()).get("POWER") == ("ON" if on else "OFF"):
                    return
        except (OSError, ValueError):
            pass
        time.sleep(0.5)
    raise Stop(f"switch {switch}: power {'on' if on else 'off'} failed")


def fw_get(ip, timeout=2):
    try:
        return fu.get_json(ip, "/api/fw", timeout=timeout)
    except (OSError, RuntimeError, ValueError):
        return None


def ping(ip):
    return subprocess.run(["ping", "-c1", "-W1", ip], stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL).returncode == 0


def upload(ip, data, cut_at=None, on_cut=None):
    """POST the file; at cut_at bytes on_cut() is called and the upload
    abandoned. Returns (status, body, cut)."""
    sess = fu.get_json(ip, "/api/session")
    hdrs = {sess.get("token_header", "X-Usbnic-Token"): sess["token"], "Origin": "http://" + ip,
            "Content-Type": "application/octet-stream"}
    s = socket.create_connection((ip, 80), timeout=20)
    head = f"POST /api/fw/update HTTP/1.1\r\nHost: {ip}\r\nContent-Length: {len(data)}\r\nConnection: close\r\n"
    head += "".join(f"{k}: {v}\r\n" for k, v in hdrs.items()) + "\r\n"
    try:
        s.sendall(head.encode())
        sent = 0
        while True:
            if cut_at is not None and sent >= min(cut_at, len(data)):
                on_cut()
                return None, b"", True
            if sent >= len(data):
                break
            s.sendall(data[sent:sent + 1024])
            sent += 1024
        s.settimeout(30)
        resp = b""
        while True:
            b = s.recv(4096)
            if not b:
                break
            resp += b
        st = int(resp.split(b" ", 2)[1]) if resp.startswith(b"HTTP/") else None
        return st, resp.split(b"\r\n\r\n", 1)[-1], False
    finally:
        s.close()


def wait_back(a, log):
    for attempt in (1, 2):
        t0 = time.monotonic()
        while time.monotonic() - t0 < 45:
            try:
                return fu.get_json(a.ip, "/api/info", timeout=2), time.monotonic() - t0
            except (OSError, RuntimeError, ValueError):
                time.sleep(0.3)
        if attempt == 1:
            log("  not back after 45 s: " + ("host USB reset, then " if a.host_reset else "") +
                "one more power cycle")
            power(a.switch, False)
            if a.host_reset:
                subprocess.run(a.host_reset, shell=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            time.sleep(a.off_s)
            power(a.switch, True)
    raise Stop("device not back after two power cycles: hold BOOT and plug it in (install UF2)")


def settle(ip, seq0, limit=150):
    """no trial, no update under way, and a new final record (or none for ~3 s)"""
    t0, stable, fw = time.monotonic(), 0, None
    while time.monotonic() - t0 < limit:
        fw = fw_get(ip)
        if fw and not fw.get("trial") and not fw.get("updating"):
            last = fw.get("last") or {}
            if last.get("seq", 0) > seq0 and last.get("state") in FINAL:
                return fw
            if last.get("seq", 0) <= seq0:
                stable += 1
                if stable >= 6:
                    return fw
        time.sleep(0.5)
    if not fw:
        raise Stop("device stopped answering")
    return fw


def run_one(a, cut_spec, files, log):
    before = fu.wait_idle(a.ip, limit=60)
    seq0 = (before.get("last") or {}).get("seq", 0)
    cur = (before["app"], before["version"])
    _name, data, hdr = next(f for f in files if (f[2]["app"], f[2]["version"]) != cur)
    kind, _, val = cut_spec.partition(":")
    if kind not in ("none", "upload", "resp", "trial", "buy"):
        raise SystemExit(f"unknown cut {cut_spec}")
    cut_t = []

    def cut():
        cut_t.append(time.monotonic())
        power(a.switch, False)
        cut_t.append(time.monotonic())

    t0 = time.monotonic()
    if kind == "upload":
        st, body, done = upload(a.ip, data, int(float(val) * len(data)), cut)
    else:
        st, body, done = upload(a.ip, data)
    t_resp = time.monotonic()
    note = ""
    if not done:
        if st != 200:
            log(f"  upload answered {st} {body[:200]!r}")
        if kind in ("resp", "trial"):
            time.sleep(max(0.0, int(val) / 1000 - (time.monotonic() - t_resp)))
            cut()
        elif kind == "buy":
            time.sleep(1.5)                     # the old image resets ~0.5 s after its answer
            while time.monotonic() - t_resp < 60 and not ping(a.ip):
                pass
            t_up = time.monotonic() - t_resp
            ms = int(val)
            if ms >= 0:                         # the request, then the off command
                threading.Thread(target=fw_get, args=(a.ip, 3), daemon=True).start()
                t_req = time.monotonic()
                time.sleep(ms / 1000)
                cut()
            else:                               # the off command, then the request
                th = threading.Thread(target=cut)
                th.start()
                time.sleep(-ms / 1000)
                t_req = time.monotonic()
                threading.Thread(target=fw_get, args=(a.ip, 3), daemon=True).start()
                th.join()
            note = (f"up (ping) {t_up:.1f} s after the answer; off sent {1000 * (cut_t[0] - t_req):+.0f} ms, "
                    f"switch answered {1000 * (cut_t[1] - t_req):+.0f} ms from the request;")
    fresh = True
    if cut_t:
        note += f" cut {cut_t[0] - t0:.2f} s after the upload start"
        time.sleep(a.off_s)
        power(a.switch, True)
        info, back = wait_back(a, log)
        fresh = info.get("uptime_s", 99) <= back + 3 and info.get("reset_reason") == "power-on/run"
        note += f"; back {back:.1f} s, uptime {info.get('uptime_s')} s, {info.get('reset_reason')}"
        if not fresh:
            note += " (NOT a fresh power-on)"
    fw = settle(a.ip, seq0)
    last = fw.get("last") or {}
    new_rec = last.get("seq", 0) > seq0
    run = (fw["app"], fw["version"])
    if run == (hdr["app"], hdr["version"]) and fw["slot"] != before["slot"]:
        res = "NEW"
    elif run == cur and fw["slot"] == before["slot"]:
        res = "OLD"
    else:
        res = "ODD"
    ok = fresh and fw["other"] == "empty" and (
        (res == "NEW" and new_rec and last.get("state") == "updated") or
        (res == "OLD" and (not new_rec or last.get("state") in ("reverted", "failed"))))
    rec = last.get("state") if new_rec else "no new record"
    if new_rec and cut_t:
        info = fu.get_json(a.ip, "/api/info")
        rec += (" [by the boot after the cut]" if last.get("session") == info.get("bb_session")
                else " [before the cut]")
    if new_rec and last.get("why"):
        rec += f": {last['why']}"
    log(f"{cut_spec:>11} {'ok ' if ok else 'BAD'} {res} {fw['app']} {fw['version']} slot {fw['slot']}, "
        f"other {fw['other']} | {rec} | {note.strip()}")
    return ok


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("fw", nargs=2, help="two .fw files for the device's board")
    ap.add_argument("--ip", required=True, help="device address")
    ap.add_argument("--switch", default=os.environ.get("USBNIC_SWITCH"),
                    help="the power switch's base URL, http://ADDR (default: USBNIC_SWITCH)")
    ap.add_argument("--cut", nargs="+", required=True, help="one or more cuts, run in order")
    ap.add_argument("--repeat", type=int, default=1, help="run the list N times")
    ap.add_argument("--off-s", type=float, default=3.0, help="seconds without power (3)")
    ap.add_argument("--host-reset", help="shell command run before the second power cycle")
    a = ap.parse_args(argv)
    if not a.switch:
        raise SystemExit("--switch or USBNIC_SWITCH needed")
    files = []
    for n in a.fw:
        with open(n, "rb") as f:
            d = f.read()
        files.append((n, d, fu.fw_header(d)))

    def log(s):
        print(time.strftime("%H:%M:%S ") + s, flush=True)
    bad = runs = 0
    try:
        for _ in range(a.repeat):
            for c in a.cut:
                runs += 1
                bad += not run_one(a, c, files, log)
    except Stop as e:
        log(f"STOP: {e}")
        return 2
    log(f"{runs} runs, {bad} BAD")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
