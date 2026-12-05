#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Update a usbnic device over its web API with a .fw file, and report the
outcome (standard library only).

  fwupdate.py FILE.fw [--ip IP] [--no-confirm] [--expect STATE]

Does what the System page does: POST /api/fw/update with the per-boot token,
then waits for the device to come back on trial and talks to it, which is
the "good start" the new image needs within its window (USB + lease + one
request from the host). It then polls GET /api/fw until the update record
says "updated", "reverted" or "failed".

--no-confirm sends nothing after the upload for the window + 20 s, so the
new image reverts (by design): a test of the revert path.

--expect STATE  exit 0 only if the outcome is STATE: updated (default),
reverted, failed, or refused (the upload itself refused, e.g. 409/422).
"""
import argparse
import http.client
import json
import re
import select
import socket
import subprocess
import sys
import time


def req(ip, method, path, headers=None, body=None, timeout=10):
    c = http.client.HTTPConnection(ip, 80, timeout=timeout)
    try:
        c.request(method, path, body=body, headers=headers or {})
        r = c.getresponse()
        return r.status, r.read()
    finally:
        c.close()


def get_json(ip, path, timeout=3):
    s, b = req(ip, "GET", path, timeout=timeout)
    if s != 200:
        raise RuntimeError(f"GET {path} -> {s}")
    return json.loads(b)


def post_stream(ip, path, headers, body, timeout=60):
    """POST body; returns (status, response body). Reads a response the
    device sends early (a refusal while the body is still going: it answers
    and closes) instead of reporting the send error."""
    s = socket.create_connection((ip, 80), timeout=timeout)
    try:
        head = f"POST {path} HTTP/1.1\r\nHost: {ip}\r\nContent-Length: {len(body)}\r\nConnection: close\r\n"
        head += "".join(f"{k}: {v}\r\n" for k, v in headers.items()) + "\r\n"
        s.sendall(head.encode())
        sent, send_error = 0, None
        while sent < len(body):
            r, _w, _x = select.select([s], [], [], 0)
            if r:                               # the device answered before the end
                break
            try:
                sent += s.send(body[sent:sent + 16384])
            except OSError as e:
                send_error = e
                break
        data = b""
        while True:
            try:
                chunk = s.recv(4096)
            except OSError:
                break
            if not chunk:
                break
            data += chunk
        if not data:
            raise OSError(f"no response ({send_error or 'connection closed'}, {sent} of {len(body)} bytes sent)")
        head, _, rest = data.partition(b"\r\n\r\n")
        status = int(head.split(b" ", 2)[1])
        return status, rest
    finally:
        s.close()


def wait_idle(ip, limit=30):
    """GET /api/fw, waiting while an update or its reboot is under way (a
    failed one restarts within ~1 s, a good one after its answer)."""
    t_end = time.monotonic() + limit
    while True:
        try:
            fw = get_json(ip, "/api/fw")
            if not fw.get("updating"):
                return fw
        except (OSError, RuntimeError, ValueError):
            pass
        if time.monotonic() > t_end:
            raise SystemExit(f"device {ip} still busy with an update after {limit} s")
        time.sleep(1)


def find_devices():
    """Device addresses of usbnic links on this PC (as tools/hosttest)."""
    out = subprocess.run(["ip", "-4", "-o", "addr", "show"], capture_output=True, text=True).stdout
    found = []
    for m in re.finditer(r"inet (\d+)\.(\d+)\.(\d+)\.(\d+)/(\d+)", out):
        a, b, c, d, n = map(int, m.groups())
        if (a == 10 and 200 <= b < 250 and d == 2 and n == 30) or (a, b, c, d, n) == (192, 168, 7, 2, 24):
            found.append(f"{a}.{b}.{c}.1")
    return found


def fw_header(data):
    """chip, board, app, version from a .fw header (core/app/fw_header.h)."""
    if data[:8] != b"USBNICFW":
        raise SystemExit("not a usbnic .fw file")

    def text(o, n):
        return data[o:o + n].split(b"\0")[0].decode("ascii", "replace")
    return {"chip": text(24, 16), "board": text(40, 32), "app": text(72, 32), "version": text(104, 48)}


def pick_device(hdr, ip):
    if ip:
        return ip
    for cand in find_devices():
        try:
            if get_json(cand, "/api/fw").get("board") == hdr["board"]:
                return cand
        except (OSError, RuntimeError, ValueError):
            continue
    raise SystemExit(f"no {hdr['board']} device found (use --ip)")


def describe(fw):
    last = fw.get("last") or {}
    s = f"{fw.get('app')} {fw.get('version')} in slot {fw.get('slot')}"
    if fw.get("trial"):
        s += f" (on trial, {fw.get('trial_left_s')} s left)"
    if last:
        s += (f"; last update: {last.get('state')} {last.get('old_app')} {last.get('old_version')} "
              f"-> {last.get('app')} {last.get('version')} ({last.get('from')} -> {last.get('to')})")
        if last.get("why"):
            s += f": {last['why']}"
    return s


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("fw")
    ap.add_argument("--ip", help="device address (default: the device of the .fw's board on this PC)")
    ap.add_argument("--no-confirm", action="store_true", help="stay silent after the upload: the update reverts")
    ap.add_argument("--expect", default="updated", choices=["updated", "reverted", "failed", "refused"])
    ap.add_argument("--timeout", type=int, default=60, help="seconds to wait for the device to come back")
    a = ap.parse_args(argv)

    with open(a.fw, "rb") as f:
        data = f.read()
    hdr = fw_header(data)
    ip = pick_device(hdr, a.ip)
    before = wait_idle(ip)
    print(f"device {ip}: {describe(before)}")
    print(f"file: {hdr['app']} {hdr['version']} for {hdr['chip']}/{hdr['board']}, {len(data)} bytes")
    if before.get("blocked"):
        print(f"upload: not sent, the device says: {before['blocked']}")
        return 0 if a.expect == "refused" else 1
    sess = get_json(ip, "/api/session")
    t0 = time.monotonic()
    try:
        s, body = post_stream(ip, "/api/fw/update", body=data,
                              headers={sess.get("token_header", "X-Usbnic-Token"): sess["token"],
                                       "Origin": "http://" + ip, "Content-Type": "application/octet-stream"})
    except OSError as e:
        print(f"upload: {e}")
        return 1
    print(f"upload: {s} {body.decode(errors='replace')} ({time.monotonic() - t0:.1f} s)")
    if s != 200:
        return 0 if a.expect == "refused" or (a.expect == "failed" and s >= 500) else 1
    window = json.loads(body).get("window_s", 120)
    seq0 = (before.get("last") or {}).get("seq", 0)

    if a.no_confirm:
        wait = window + 20
        print(f"staying silent for {wait} s: the new image should revert")
        time.sleep(wait)
    else:
        time.sleep(2)                       # the device resets ~0.5 s after the response
    deadline = time.monotonic() + a.timeout + (0 if a.no_confirm else window)
    fw, seen_trial = None, False
    while time.monotonic() < deadline:
        try:
            fw = get_json(ip, "/api/fw", timeout=2)
        except (OSError, RuntimeError, ValueError):
            time.sleep(1)
            continue
        if fw.get("trial"):
            if not seen_trial:
                print(f"back after {time.monotonic() - t0:.1f} s, on trial: {describe(fw)}")
            seen_trial = True
            time.sleep(0.5)
            continue
        last = fw.get("last") or {}
        if last.get("seq", 0) > seq0 and last.get("state") in ("updated", "reverted", "failed"):
            break
        time.sleep(0.5)
    if not fw:
        print("device did not come back")
        return 1
    state = (fw.get("last") or {}).get("state")
    print(f"result after {time.monotonic() - t0:.1f} s: {describe(fw)}")
    return 0 if state == a.expect else 1


if __name__ == "__main__":
    sys.exit(main())
