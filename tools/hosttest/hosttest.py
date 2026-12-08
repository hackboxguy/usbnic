#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""usbnic host regression test (Linux, Python 3 standard library only).

Runs against a usbnic device that is plugged in and has handed the host a
DHCP lease. Checks: DHCP lease, own-name DNS (+ REFUSED / FORMERR / NODATA),
mDNS, page, /api/info, the CSRF matrix, download (CRC + throughput),
upload throughput and, with --reflash, a software-BOOTSEL reflash.

  tools/hosttest/hosttest.py                       # all checks except reflash
  tools/hosttest/hosttest.py --runs 5 --kb 2048    # throughput: median of 5 x 2 MB
  tools/hosttest/hosttest.py --reflash out/x.uf2   # also reflash via BOOTSEL
  tools/hosttest/hosttest.py --fw A.fw B.fw        # also firmware update: refusals, there and back
  tools/hosttest/hosttest.py --json result.json
  tools/hosttest/hosttest.py --live-tip             # tapster: tap the armed tip on purpose

tapster: by default nothing is tapped on an armed tip and nothing presses ON or
PLAY; with the tip not playing, pulse tests toggle the line only (unarmed=1).
Every run ends by cancelling the job and, on tapster, a HID ABORT of all tips,
then checks the tip is released, also after a failure, Ctrl-C or SIGTERM.

Exit status 0 only if every check passed.
"""
import argparse
import glob
import hashlib
import http.client
import json
import os
import random
import re
import select
import signal
import socket
import statistics
import struct
import subprocess
import sys
import threading
import time
import zlib

sys.dont_write_bytecode = True                  # no __pycache__ in the tree
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wsclient  # noqa: E402  (tools/hosttest/wsclient.py, stdlib only)

# from GET /api/session (main() fills them in; these are older firmware's)
TOKEN_HEADER = "X-Probe-Token"
ALIAS = "probe.usb"

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


class Report:
    def __init__(self):
        self.results = []

    def check(self, name, ok, detail=""):
        self.results.append({"check": name, "pass": bool(ok), "detail": detail})
        print(f"  {'PASS' if ok else 'FAIL'}  {name}" + (f"  ({detail})" if detail else ""))
        return ok

    def section(self, title):
        print(f"\n[{title}]")

    @property
    def failed(self):
        return [r for r in self.results if not r["pass"]]


# lwIP heap the device must keep free at any time (one DHCP/DNS/mDNS reply
# plus ARP); the server holds back response data below its own reserve
MEM_MARGIN = 2048

# ---------------------------------------------------------------- HTTP

def req(ip, method, path, headers=None, body=None, timeout=10):
    """Returns (status, headers dict lower-case, body bytes)."""
    c = http.client.HTTPConnection(ip, 80, timeout=timeout)
    c.putrequest(method, path, skip_host=True, skip_accept_encoding=True)
    h = {"Host": ip}
    h.update(headers or {})
    for k, v in h.items():
        if v is not None:
            c.putheader(k, v)
    if body is not None:
        c.putheader("Content-Length", str(len(body)))
    c.endheaders()
    if body is not None:
        c.send(body)
    r = c.getresponse()
    data = r.read()
    hdrs = {}
    for k, v in r.getheaders():                 # repeated headers (two CSPs) joined, as HTTP allows
        hdrs[k.lower()] = hdrs[k.lower()] + ", " + v if k.lower() in hdrs else v
    c.close()
    return r.status, hdrs, data


def find_devices():
    """Device addresses of usbnic links on this PC: the host side holds .2 of
    a UID-derived 10.200-249.x.0/30, or 192.168.7.2/24 (fixed-address build)."""
    out = subprocess.run(["ip", "-4", "-o", "addr", "show"], capture_output=True, text=True).stdout
    found = []
    for m in re.finditer(r"inet (\d+)\.(\d+)\.(\d+)\.(\d+)/(\d+)", out):
        a, b, c, d, n = map(int, m.groups())
        if (a == 10 and 200 <= b < 250 and d == 2 and n == 30) or (a, b, c, d, n) == (192, 168, 7, 2, 24):
            found.append(f"{a}.{b}.{c}.1")
    return found


class MemPeaks:
    """lwIP heap peak per test section: read lwip_mem_max, then restart it
    (POST /api/diag/reset-max; firmware without it gives one peak for all)."""
    def __init__(self, ip, token):
        self.ip, self.token, self.peaks = ip, token, []
        self.ok = bool(token)
        self.reset()

    def reset(self):
        if self.ok:
            s, _, _ = req(self.ip, "POST", "/api/diag/reset-max", headers={TOKEN_HEADER: self.token})
            self.ok = s == 200

    def mark(self, name):
        i = get_info(self.ip)
        self.peaks.append({"section": name, "lwip_mem_max": i.get("lwip_mem_max"),
                           "heap_arena": i.get("heap_arena"), "txq_max": i.get("txq_max")})
        self.reset()


def get_info(ip):
    s, _, b = req(ip, "GET", "/api/info")
    if s != 200:
        raise RuntimeError(f"/api/info -> {s}")
    return json.loads(b)


# ---------------------------------------------------------------- DNS

def dns_query(name, qtype=1, tid=None):
    tid = random.randint(0, 0xFFFF) if tid is None else tid
    hdr = struct.pack(">HHHHHH", tid, 0x0100, 1, 0, 0, 0)
    qn = b"".join(bytes([len(p)]) + p.encode() for p in name.split(".")) + b"\0"
    return tid, hdr + qn + struct.pack(">HH", qtype, 1)


def dns_send(server, pkt, port=53, timeout=2.0, src=None):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(timeout)
    if src:
        s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(src))
        s.bind((src, 0))
    try:
        s.sendto(pkt, (server, port))
        d, a = s.recvfrom(1500)
        return d, a
    except socket.timeout:
        return None, None
    finally:
        s.close()


def dns_parse(d):
    tid, fl, qd, an, ns, ar = struct.unpack(">HHHHHH", d[:12])
    ip = ".".join(map(str, d[-4:])) if an else None
    return {"id": tid, "qr": fl >> 15, "aa": (fl >> 10) & 1, "rd": (fl >> 8) & 1,
            "ra": (fl >> 7) & 1, "rcode": fl & 0xF, "qd": qd, "an": an, "ip": ip}


def test_dns(rep, ip, info):
    rep.section("DNS (own names, REFUSED for the rest)")
    host = info["hostname"]
    for name in (host + ".usb", host + ".local", ALIAS, host.upper() + ".USB"):
        tid, pkt = dns_query(name)
        d, _ = dns_send(ip, pkt)
        r = dns_parse(d) if d else None
        rep.check(f"A {name}", r and r["id"] == tid and r["rcode"] == 0 and r["aa"] == 1
                  and r["an"] == 1 and r["ip"] == ip and r["ra"] == 0, json.dumps(r))
    tid, pkt = dns_query(host + ".usb", 28)
    d, _ = dns_send(ip, pkt)
    r = dns_parse(d) if d else None
    rep.check(f"AAAA {host}.usb -> NODATA", r and r["rcode"] == 0 and r["an"] == 0, json.dumps(r))
    # foreign names, also with the DHCP domain "usb" appended (seen from Android)
    for name in ("example.com", "wpad.example.net", "connectivitycheck.gstatic.com.usb",
                 "www.example.com.usb", "x" + host + ".usb", host + ".usb.usb", "probe.local"):
        tid, pkt = dns_query(name)
        d, _ = dns_send(ip, pkt)
        r = dns_parse(d) if d else None
        rep.check(f"A {name} -> REFUSED", r and r["id"] == tid and r["rcode"] == 5 and r["an"] == 0,
                  json.dumps(r))
    # compression pointer in the question -> FORMERR, question not echoed
    bad = struct.pack(">HHHHHH", 0x1234, 0x0100, 1, 0, 0, 0) + b"\xc0\x0c" + struct.pack(">HH", 1, 1)
    d, _ = dns_send(ip, bad)
    r = dns_parse(d) if d else None
    rep.check("malformed query -> FORMERR", r and r["rcode"] == 1 and r["qd"] == 0 and len(d) == 12,
              json.dumps(r))
    # a response packet must be ignored (no reply)
    resp = bytearray(dns_query("example.com")[1])
    resp[2] |= 0x80
    d, _ = dns_send(ip, bytes(resp), timeout=1.0)
    rep.check("response packet ignored", d is None)


def test_mdns(rep, ip, info):
    rep.section("mDNS")
    name = info["hostname"] + ".local"
    _, pkt = dns_query(name, tid=0)
    d, a = dns_send("224.0.0.251", pkt, port=5353, src=info["host_ip"])
    rep.check(f"mDNS A {name}", d is not None and a[0] == ip and d[-4:] == socket.inet_aton(ip),
              f"reply from {a[0] if a else None}")


# ---------------------------------------------------------------- link / DHCP

def test_link(rep, ip, info):
    rep.section("link and DHCP")
    out = subprocess.run(["ip", "-4", "-o", "route", "get", ip], capture_output=True, text=True).stdout
    m = re.search(r"dev (\S+) src (\S+)", out)
    dev, src = (m.group(1), m.group(2)) if m else (None, None)
    rep.check("route to device", m is not None, out.strip())
    rep.check("host address = leased address", src == info["host_ip"], f"{dev} {src}, device leased {info['host_ip']}")
    rep.check("device reports an active lease", info.get("lease_active") is True and info.get("dhcp_leases", 0) >= 1,
              f"dhcp_leases={info.get('dhcp_leases')}")
    if dev:
        mac = open(f"/sys/class/net/{dev}/address").read().strip()
        drv = os.path.basename(os.path.realpath(f"/sys/class/net/{dev}/device/driver"))
        rep.check("host driver is cdc_ncm", drv == "cdc_ncm", f"{dev} {mac} driver={drv}")
        # host-side MAC: locally-administered bit clear (Linux names it eth%d,
        # Android 13/14 and vendor images manage only eth*; plan 7.4)
        rep.check("host MAC is not locally administered", not int(mac[:2], 16) & 2, mac)
        out = subprocess.run(["ip", "-4", "-o", "route", "show", "default"], capture_output=True, text=True).stdout
        rep.check("no default route via the device", f"dev {dev} " not in out + " ", out.strip() or "none")
        test_dhcp_router(rep, dev, mac)
    return dev


def dhcp_discover(dev, mac, vendor):
    """DISCOVER on dev from mac with option 60 = vendor (None: absent).
    Returns the reply's options {code: bytes}. Needs root (port 68)."""
    xid = os.urandom(4)
    p = struct.pack("!BBBB4sHH4s4s4s4s16s64s128s", 1, 1, 6, 0, xid, 0, 0x8000, bytes(4), bytes(4),
                    bytes(4), bytes(4), bytes.fromhex(mac.replace(":", "")) + bytes(10), bytes(64),
                    bytes(128)) + bytes([99, 130, 83, 99, 53, 1, 1])
    if vendor is not None:
        p += bytes([60, len(vendor)]) + vendor.encode()
    p += bytes([55, 3, 1, 3, 6, 255])
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_BINDTODEVICE, dev.encode())
        s.bind(("0.0.0.0", 68))
        s.settimeout(2)
        s.sendto(p, ("255.255.255.255", 67))
        while True:
            d, _ = s.recvfrom(1500)
            if d[4:8] == xid and d[236:240] == bytes([99, 130, 83, 99]):
                break
    finally:
        s.close()
    opts, o = {}, 240
    while o < len(d) and d[o] != 255:
        if d[o] == 0:
            o += 1
            continue
        opts[d[o]] = d[o + 2:o + 2 + d[o + 1]]
        o += 2 + d[o + 1]
    return opts


def test_dhcp_router(rep, dev, mac):
    """The router option (default route) goes to Android only: it would take
    over the default route of a Windows or Linux PC (plan 7.4)."""
    if os.geteuid() != 0:
        print("  SKIP  DHCP router option per vendor class (needs root: sudo hosttest.py)")
        return
    for vendor, want in (("android-dhcp-17", True), ("android-dhcp-14", True),
                         ("MSFT 5.0", False), ("dhcpcd-10.0.0:Linux", False), (None, False)):
        try:
            o = dhcp_discover(dev, mac, vendor)
            got = 3 in o
            detail = f"offer, router {socket.inet_ntoa(o[3]) if got else 'absent'}"
            ok = o.get(53) == b"\x02" and got == want
        except OSError as e:
            ok, detail = False, f"no offer ({e})"
        rep.check(f"DHCP vendor {vendor!r}: router option {'given' if want else 'absent'}", ok, detail)


# ---------------------------------------------------------------- page, info

def test_page(rep, ip, info):
    rep.section("page and /api/info")
    s, h, b = req(ip, "GET", "/")
    page = b.decode(errors="replace")
    rep.check("GET / -> 200 html", s == 200 and "text/html" in h.get("content-type", ""), f"{s} {len(b)} B")
    m = re.search(r'data-token="([0-9a-f]{32})"', page)
    if m:                                       # phase 1 page: SSI-embedded values
        token, nonce = m.group(1), re.search(r'data-nonce="([0-9a-f]+)"', page).group(1)
        rep.check("page carries token and nonce", nonce == info["nonce"])
    else:                                       # own server: GET /api/session
        s, _, b = req(ip, "GET", "/api/session")
        sess = json.loads(b) if s == 200 else {}
        token, nonce = sess.get("token"), sess.get("nonce")
        rep.check("GET /api/session: token, nonce, seen_from = leased address",
                  s == 200 and token and len(token) == 32 and nonce == info["nonce"]
                  and sess.get("seen_from") == info["host_ip"], f"{s} seen_from={sess.get('seen_from')}")
    tok = re.match("[0-9a-f]{32}$", token or "")
    types = {"/app.js": "text/javascript", "/usbnic.js": "text/javascript", "/usbnic.css": "text/css",
             "/system": "text/html", "/system.js": "text/javascript", "/favicon.svg": "image/svg+xml"}
    for p, t in types.items():
        s, hp, b = req(ip, "GET", p)
        rep.check(f"GET {p} -> 200 {t}", s == 200 and len(b) > 100 and hp.get("content-type", "").startswith(t),
                  f"{s} {hp.get('content-type')} {len(b)} B")
    csp = h.get("content-security-policy", "")
    rep.check("app page CSP: default-src 'self', connect-src 'self', never framed",
              "default-src 'self'" in csp and "connect-src 'self'" in csp and "frame-ancestors 'none'" in csp, csp)
    _, hs, sb = req(ip, "GET", "/system")
    csp = hs.get("content-security-policy", "")
    rep.check("/system CSP: default-src 'self', connect-src * (the CSRF self-test's cross-origin request)",
              "default-src 'self'" in csp and "connect-src *" in csp and "frame-ancestors 'none'" in csp, csp)
    sysp = sb.decode(errors="replace")
    ctl = ('id="bootsel"', 'id="csrf_run"', 'id="log"', 'id="fwfile"', 'id="fwinstall"', 'id="fwslots"', 'id="counters"')
    rep.check("/system has the system controls (bootloader, CSRF self-test, log, firmware update, counters)",
              all(c in sysp for c in ctl), ", ".join(c for c in ctl if c not in sysp) or "all")
    rep.check("/ (the app's page) has none of them", not any(c in page for c in ctl),
              ", ".join(c for c in ctl if c in page) or "none")
    rep.check("no inline script, style or event handlers on / and /system",
              not re.search(r"<script>|<style|\son[a-z]+=|style=", page + sysp))
    s, _, _ = req(ip, "GET", "/nonexistent")
    rep.check("GET /nonexistent -> 404", s == 404, str(s))
    need = ("fw_variant", "fw_build", "board", "chip", "uid", "hostname", "ip", "host_ip",
            "ncm_profile", "mounted", "usb_config")
    missing = [k for k in need if k not in info]
    rep.check("/api/info has the expected keys", not missing, f"missing {missing}" if missing else
              f"{info['fw_variant']} {info['fw_build']} {info['board']} {info['chip']} {info['ncm_profile']}")
    rep.check("hostname matches uid", info["hostname"].endswith(info["uid"][-4:].lower()), info["hostname"])
    parts = info.get("loop_part_max", [])     # 12 steps: core/diag/stats.h (11: the WebSocket step)
    rep.check("/api/info loop_part_max: one peak per main-loop step (12)", len(parts) == 12,
              f"{len(parts)}: {parts}")
    if "api" in info:                          # phase 2 identity (plan 7.1, 7.2)
        app = info["app"]["name"]
        uid = bytes.fromhex(info["uid"])
        derived = f"10.{200 + uid[6] % 50}.{uid[7]}.1"
        if ip == "192.168.7.1":
            print("  INFO  fixed-address build (USBNIC_FIXED_IP): /30 check skipped")
        else:
            rep.check("address is the UID-derived /30 (plan 7.2)", ip == derived and info["host_ip"] ==
                      derived[:-1] + "2", f"{ip}, host {info['host_ip']}, expected {derived}")
        rep.check("hostname <app>-<4 hex>, alias <app>.usb", info["hostname"] == f"{app}-{info['uid'][-4:].lower()}"
                  and ALIAS == f"{app}.usb", f"{info['hostname']}, {ALIAS}")
    if "usb_layout" in info:                    # phase 2b: layout -> PID (core/usb/usb_layout.c)
        check_usb_layout(rep, info)
    return tok.group(0) if tok else None


LAYOUT_PIDS = {"ncm": "4001", "ncm+tapster-hid": "4002"}
APP_LAYOUTS = {"probe": "ncm", "wsled": "ncm", "tapster": "ncm+tapster-hid"}


def usb_sysfs_dev(uid):
    """sysfs directory of the device with this serial (Linux), or None."""
    for d in glob.glob("/sys/bus/usb/devices/*/serial"):
        try:
            if open(d).read().strip() == uid:
                return os.path.dirname(d)
        except OSError:
            pass
    return None


def check_usb_layout(rep, info):
    """The layout the app should have, and what this host enumerated (sysfs)."""
    lay, app = info["usb_layout"], info["app"]["name"]
    if app in APP_LAYOUTS:
        rep.check(f"USB layout of {app} is {APP_LAYOUTS[app]}", lay == APP_LAYOUTS[app], lay)
    dev = usb_sysfs_dev(info["uid"])
    if not dev:
        print("  INFO  USB device not found in sysfs (not Linux, or behind a VM): PID check skipped")
        return
    pid = open(os.path.join(dev, "idProduct")).read().strip()
    vid = open(os.path.join(dev, "idVendor")).read().strip()
    rep.check(f"enumerated VID:PID matches layout {lay}", vid == "cafe" and pid == LAYOUT_PIDS.get(lay),
              f"{vid}:{pid}")


def app_n(info, key):
    """App counter: under "app" since the app API (phase 2), top level before."""
    return info.get("app", {}).get(key, info.get(key, 0))


def browser_dom(url):
    """Rendered DOM from headless Chromium, or None if there is none. Runs as
    the invoking user when hosttest itself runs under sudo."""
    import shutil
    exe = next((shutil.which(x) for x in ("chromium", "chromium-browser", "google-chrome") if shutil.which(x)), None)
    if not exe:
        return None
    import tempfile
    with tempfile.TemporaryDirectory() as prof:
        cmd = [exe, "--headless=new", "--disable-gpu", "--no-first-run", f"--user-data-dir={prof}",
               "--virtual-time-budget=6000", "--dump-dom", url]
        if os.geteuid() == 0 and os.environ.get("SUDO_USER"):
            os.chmod(prof, 0o777)
            cmd = ["sudo", "-u", os.environ["SUDO_USER"]] + cmd
        try:
            return subprocess.run(cmd, capture_output=True, text=True, timeout=60).stdout
        except (OSError, subprocess.TimeoutExpired):
            return None


class Browser:
    """Headless Chromium driven over its DevTools WebSocket (wsclient), for
    pages that need clicks and live state, not just a rendered DOM. None of
    it leaves this PC: DevTools listens on 127.0.0.1 only."""

    @staticmethod
    def start():
        import shutil
        exe = next((shutil.which(x) for x in ("chromium", "chromium-browser", "google-chrome") if shutil.which(x)), None)
        if not exe:
            return None
        try:
            return Browser(exe)
        except (OSError, RuntimeError, StopIteration, ValueError) as e:
            print(f"  (headless Chromium did not start: {e!r})")
            return None

    def __init__(self, exe):
        import shutil
        import tempfile
        import urllib.request
        self.prof = tempfile.mkdtemp()
        cmd = [exe, "--headless=new", "--disable-gpu", "--no-first-run", f"--user-data-dir={self.prof}",
               "--remote-debugging-port=0", "about:blank"]
        if os.geteuid() == 0 and os.environ.get("SUDO_USER"):
            os.chmod(self.prof, 0o777)
            cmd = ["sudo", "-u", os.environ["SUDO_USER"]] + cmd
        self.p = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.ws = None
        f = os.path.join(self.prof, "DevToolsActivePort")
        for _ in range(150):
            if os.path.exists(f) and open(f).read().count("\n") >= 1:
                break
            time.sleep(0.1)
        else:
            self.close()
            raise RuntimeError("no DevToolsActivePort")
        port = int(open(f).read().split("\n")[0])
        tabs = json.load(urllib.request.urlopen(f"http://127.0.0.1:{port}/json/list", timeout=5))
        page = next(t for t in tabs if t["type"] == "page")
        path = page["webSocketDebuggerUrl"].split(f":{port}", 1)[1]
        self.ws = wsclient.WsClient("127.0.0.1", None, origin=False, protocols=False, host=f"127.0.0.1:{port}",
                                    path=path, port=port, timeout=10)
        self.n, self.events, self._rm = 0, [], shutil.rmtree
        for m in ("Runtime.enable", "Network.enable", "Page.enable", "Log.enable"):
            self.call(m)

    def call(self, method, timeout=30, **params):
        self.n += 1
        my = self.n
        self.ws.send_frame(wsclient.OP_TEXT, json.dumps({"id": my, "method": method, "params": params}).encode())
        t_end = time.monotonic() + timeout
        while True:
            _, op, p, _ = self.ws.recv_frame(max(0.1, t_end - time.monotonic()))
            m = json.loads(p)
            if m.get("id") == my:
                if "error" in m:
                    raise RuntimeError(m["error"])
                return m.get("result", {})
            self.events.append(m)

    def js(self, expr, timeout=30):
        r = self.call("Runtime.evaluate", timeout, expression=expr, awaitPromise=True, returnByValue=True)
        if "exceptionDetails" in r:
            raise RuntimeError(r["exceptionDetails"].get("exception", {}).get("description", "exception"))
        return r["result"].get("value")

    def wait(self, expr, timeout=20):
        """the first truthy value of expr within timeout, else None"""
        t_end = time.monotonic() + timeout
        while time.monotonic() < t_end:
            try:
                v = self.js(expr)
            except RuntimeError:
                v = None
            if v:
                return v
            time.sleep(0.2)
        return None

    def errors(self):
        """exceptions and console errors the page raised so far (not failed
        requests: an unplug fails the poll in flight, as intended)"""
        out = []
        for e in self.events:
            m, p = e.get("method"), e.get("params", {})
            if m == "Runtime.exceptionThrown":
                out.append(p["exceptionDetails"].get("text", "") + " " +
                           p["exceptionDetails"].get("exception", {}).get("description", ""))
            elif m == "Log.entryAdded" and p["entry"].get("level") == "error" and p["entry"].get("source") != "network":
                out.append(p["entry"].get("text", ""))
        return out

    def close(self):
        if self.ws:
            try:
                self.ws.sock.close()
            except OSError:
                pass
        self.p.terminate()
        try:
            self.p.wait(10)
        except subprocess.TimeoutExpired:
            self.p.kill()
        import shutil
        shutil.rmtree(self.prof, ignore_errors=True)


def test_page_live(rep, ip, info, token, app):
    """The page side of the stream (/usbnic-ws.js) in a real browser, on
    probe's page: the CSP lets the page reach its own device and nothing
    else, the token is never in a URL, the live log (text only, capped), the
    stream test, takeover without a reconnect loop, and a reconnect by itself
    after the device left the bus. Returns the tx_drops the unplug caused."""
    rep.section("page: live stream in headless Chromium (/usbnic-ws.js)")
    if app != "probe":
        print(f"  SKIP  live page checks (probe's page; app {app!r})")
        return 0
    b = Browser.start()
    if b is None:
        print("  SKIP  live page checks (no headless Chromium on this PC)")
        return 0
    drops = 0
    LIVE = "window.usbnicLive"
    try:
        b.call("Page.navigate", url=f"http://{ip}/")
        st = b.wait(f"{LIVE} && usbnicLive.state === 'open' && usbnicLive.channelState().stream !== null && "
                    "JSON.stringify(usbnicLive.channelState())", 20)
        rep.check("the page opens the stream and subscribes to log and probe.stream (CSP connect-src 'self' "
                  "admits ws:// to the same host in Chromium)", st == '{"log":true,"stream":true}',
                  f"{st}; errors {b.errors()[:2]}")
        urls = [e["params"]["url"] for e in b.events if e.get("method") == "Network.webSocketCreated"]
        hs = [e["params"]["request"]["headers"] for e in b.events
              if e.get("method") == "Network.webSocketWillSendHandshakeRequest"]
        proto = next((v for h in hs for k, v in h.items() if k.lower() == "sec-websocket-protocol"), "")
        rep.check("the WebSocket URL is ws://<host>/api/ws, without the token; the token goes as a subprotocol",
                  urls == [f"ws://{ip}/api/ws"] and token not in "".join(urls) + b.js("location.href")
                  and f"t.{token}" in proto, f"{urls}, protocol header {'with' if token in proto else 'WITHOUT'} the token")
        v = b.js("new Promise((ok) => { document.addEventListener('securitypolicyviolation', "
                 "(e) => ok(e.violatedDirective + ' ' + e.blockedURI), {once: true}); "
                 f"try {{ new WebSocket('ws://{info['host_ip']}:9/x'); }} catch (e) {{ ok('threw ' + e.name); }} "
                 "setTimeout(() => ok('allowed'), 3000); })")
        rep.check("the CSP is in force: a WebSocket to any other host is refused", v != "allowed", v)

        # the live log: the ring arrived; device text is never markup; the view is capped
        rep.check("live log: the ring arrived (ws: stream open in it)",
                  b.wait("usbnicLive.logLines().some((l) => l.includes('ws: stream open'))", 10) is True)
        mark = "<b>usbnic-markup</b>"
        try:
            k = socket.create_connection((ip, 80), timeout=5)
            k.sendall(f"GET /{mark} HTTP/1.1\r\nHost: {ip}\r\nConnection: close\r\n\r\n".encode())
            k.recv(4096)
            k.close()
        except OSError:
            pass
        shown = b.wait("usbnicLive.logLines().some((l) => l.includes('usbnic-markup')) && "
                       "document.getElementById('lg').textContent.includes('<b>usbnic-markup</b>')", 10)
        rep.check("live log renders device text as text: a logged '<b>' shows as characters, no element",
                  shown is True and b.js("document.querySelector('#lg *') === null") is True, str(shown))
        n0 = b.js("usbnicLive.logLines().length")
        for i in range(620):
            req(ip, "GET", f"/no-such-page-cap-{i}")
        b.wait("usbnicLive.logLines().some((l) => l.includes('no-such-page-cap-619'))", 15)
        n1, shown_lines = b.js("[usbnicLive.logLines().length, document.getElementById('lg').textContent.split('\\n').length]")
        rep.check("live log keeps at most 500 lines (620 new ones logged)", n1 == 500 and shown_lines == 500,
                  f"{n0} -> {n1} lines, {shown_lines} shown")

        # the stream test button
        b.js("document.getElementById('st_kb').value = '4096'; document.getElementById('st_run').click()")
        res = b.wait("document.getElementById('st_res').dataset.result", 60)
        rows = b.js("[...document.querySelectorAll('#st_res tr')].map((r) => r.textContent).join(' | ')")
        rep.check("page stream test (4 MB): PASS (>= 400 KB/s, every message in order and intact)", res == "pass", rows)

        # takeover: another client takes the stream; the page says so and does not retry
        o0 = get_info(ip)["ws"]["opens"]
        other = wsclient.WsClient(ip, token)
        other.recv_control()
        taken = b.wait("usbnicLive.state === 'taken' && usbnicLive.closeCode", 5)
        time.sleep(8)
        o1 = get_info(ip)["ws"]
        rep.check("taken over (4000): the page shows it, offers 'Take it back', and does not reconnect by itself",
                  taken == 4000 and b.js("usbnicLive.state") == "taken" and o1["opens"] == o0 + 1 and ws_alive(other)
                  and b.js("!document.querySelector('#live button').hidden") is True,
                  f"close {taken}, opens +{o1['opens'] - o0} in 8 s (the other client's)")
        b.js("document.querySelector('#live button').click()")
        back = b.wait("usbnicLive.state === 'open'", 5)
        code = ws_close_code(other)[0]
        rep.check("'Take it back' reopens the page's stream; the other client gets 4000",
                  back is True and code == 4000, f"page {b.js('usbnicLive.state')}, other client {code}")

        # an unplug: the stream dies without a close; the page notices and reconnects by itself
        d0 = get_info(ip)
        a0 = b.js("usbnicLive.attempts")
        s, _, _ = req(ip, "POST", "/api/diag/usb-reconnect", headers={TOKEN_HEADER: token})
        noticed = b.wait("usbnicLive.attempts > " + str(a0), 40)
        wait_info(ip, 40)
        again = b.wait("usbnicLive.state === 'open' && usbnicLive.opens", 40)
        d1 = get_info(ip)
        drops = d1["tx_drops"] - d0["tx_drops"]
        a1 = b.js("usbnicLive.attempts")
        fresh = b.wait("JSON.stringify(usbnicLive.channelState()) === '{\"log\":true,\"stream\":true}'", 5)
        rep.check("after an unplug (usb-reconnect) the page reconnects by itself, with backoff (a few tries, "
                  "not a storm), and its channels are back",
                  s == 200 and noticed and again and fresh and 1 <= a1 - a0 <= 6 and d1["ws"]["connected"],
                  f"tries {a1 - a0}, opens +{d1['ws']['opens'] - d0['ws']['opens']}, last retry gap "
                  f"{b.js('usbnicLive.retryMs')} ms")
        errs = [e for e in b.errors() if f"{info['host_ip']}:9" not in e]   # the CSP probe's own
        rep.check("no script errors on the page", not errs, "; ".join(errs[:3]))
    except Exception as e:                                      # noqa: BLE001
        rep.check("live page checks ran", False, repr(e))
    finally:
        b.close()
    return drops


def test_page_shell(rep, ip, info):
    """The shell's header and /system's version line, rendered in a real browser."""
    dom = browser_dom(f"http://{ip}/system")
    if dom is None:
        print("  SKIP  page shell version line (no headless Chromium on this PC)")
        return
    m = re.search(r'id="fwver"[^>]*>([^<]*)<', dom)
    want = (f"{info['app']['name']} · fw {info['fw_build']} · {info['board']} ({info['chip']})"
            f" · built {info['build_date']} · api {info['api']}")
    got = m.group(1).replace("&amp;", "&") if m else None
    rep.check("/system shows app, firmware version, board, build date, api (= /api/info)", got == want,
              got or "no #fwver in the rendered /system")
    dom = browser_dom(f"http://{ip}/") or ""
    m = re.search(r'class="ver"[^>]*>([^<]*)<', dom)
    rep.check("app page header: firmware version (= /api/info), link to /system",
              m and m.group(1) == info["fw_build"] and 'href="/system"' in dom, m.group(1) if m else "no header")
    rep.check("app page (rendered) has no system controls", not re.search(r'id="(bootsel|csrf_run|log|counters)"', dom))


def own_server(ip):
    s, _, _ = req(ip, "GET", "/api/session")
    return s == 200


def test_http_server(rep, ip, info):
    """Checks for the own HTTP server (phase 2): rebinding, methods, keep-alive."""
    rep.section("HTTP server (Host check on GET, methods, keep-alive)")
    for path in ("/", "/api/info", "/api/session", "/api/log"):
        s, _, b = req(ip, "GET", path, headers={"Host": "evil.example"})
        rep.check(f"GET {path} with Host=evil.example -> 403 (DNS rebinding)", s == 403, str(s))
    s, _, _ = req(ip, "GET", "/api/info", headers={"Host": None})
    rep.check("GET without Host -> 403", s == 403, str(s))
    s, _, _ = req(ip, "GET", "/api/info", headers={"Host": info["hostname"] + ".local:80"})
    rep.check("GET with Host=<host>.local:80 -> 200", s == 200, str(s))
    s, h, _ = req(ip, "OPTIONS", "/api/csrf-check", headers={"Origin": "http://evil.example"})
    rep.check("OPTIONS -> 405, no CORS headers",
              s == 405 and not [k for k in h if k.startswith("access-control-")], str(s))
    s, _, _ = req(ip, "PUT", "/api/csrf-check", body=b"x")
    rep.check("PUT -> 405", s == 405, str(s))
    # all slots held by idle keep-alive connections (a browser after a page
    # with polls): a new connection must be answered, not reset; the server
    # closes the idle one that waited longest
    if "http_evicted" in info:
        held = []
        try:
            for _ in range(5):
                k = http.client.HTTPConnection(ip, 80, timeout=5)
                k.request("GET", "/favicon.svg", headers={"Host": ip})
                k.getresponse().read()
                held.append(k)
            before = json.loads(req(ip, "GET", "/api/info")[2])          # 6th connection
            s, _, b = req(ip, "GET", "/usbnic.css")
            after = json.loads(req(ip, "GET", "/api/info")[2])
            rep.check("5 idle keep-alive connections held: new connections answered, idle ones closed for them "
                      "(http_evicted), none refused",
                      s == 200 and after["http_evicted"] > info["http_evicted"] and after["http_refused"] == before["http_refused"]
                      == info["http_refused"], f"{s}, evicted +{after['http_evicted'] - info['http_evicted']}, "
                      f"refused +{after['http_refused'] - info['http_refused']}")
        except OSError as e:
            rep.check("5 idle keep-alive connections held: new connection answered", False, repr(e))
        finally:
            for k in held:
                k.close()
    # keep-alive: three requests on one connection
    c = http.client.HTTPConnection(ip, 80, timeout=5)
    ok = True
    for p in ("/api/info", "/usbnic.css", "/api/session"):
        c.request("GET", p, headers={"Host": ip})
        r = c.getresponse()
        r.read()
        ok &= r.status == 200 and r.getheader("Connection", "").lower() == "keep-alive"
    sock_same = c.sock is not None
    c.close()
    rep.check("keep-alive: 3 requests on one connection", ok and sock_same)
    # pipelined: two requests in one write
    sk = socket.create_connection((ip, 80), timeout=5)
    sk.sendall(f"GET /api/session HTTP/1.1\r\nHost: {ip}\r\n\r\nGET /usbnic.css HTTP/1.1\r\nHost: {ip}\r\nConnection: close\r\n\r\n".encode())
    data = b""
    while True:
        d = sk.recv(65536)
        if not d:
            break
        data += d
    sk.close()
    rep.check("pipelined requests answered in order", data.count(b"HTTP/1.1 200") == 2
              and data.index(b"application/json") < data.index(b"text/css"))
    # malformed / limits
    sk = socket.create_connection((ip, 80), timeout=5)
    sk.sendall(b"GET / HTTP/1.1\r\nHost: " + ip.encode() + b"\r\nX-Pad: " + b"a" * 2000 + b"\r\n\r\n")
    d = sk.recv(4096)
    sk.close()
    rep.check("header > 1 KB -> 431", d.startswith(b"HTTP/1.1 431"), d[:20].decode(errors="replace"))
    s, _, _ = req(ip, "POST", "/api/action/none", headers={TOKEN_HEADER: "0" * 32}, body=os.urandom(32768))
    rep.check("refused POST with 32 KB body: 403 arrives (body drained, no RST)", s == 403, str(s))
    s, _, _ = req(ip, "GET", "/api/bb9.txt")
    rep.check("GET /api/bb9.txt -> 404", s == 404, str(s))
    # flight-recorder downloads keep no shared state: overlapping ones stay
    # intact. Older boots' slots do not change during the test; take the
    # longest (any slot past two 1460 B send chunks interleaves).
    slots = {}
    for n in (1, 2, 3):
        s, _, body = req(ip, "GET", f"/api/bb{n}.txt")
        if s == 200:
            slots[n] = body
    if slots and max(len(v) for v in slots.values()) >= 3000:
        import concurrent.futures
        n = max(slots, key=lambda k: len(slots[k]))
        with concurrent.futures.ThreadPoolExecutor(4) as ex:
            outs = list(ex.map(lambda p: req(ip, "GET", p)[2], [f"/api/bb{n}.txt"] * 4))
        rep.check(f"4 overlapping /api/bb{n}.txt downloads equal a single one",
                  all(o == slots[n] for o in outs), f"{len(slots[n])} B")
    else:
        print("  SKIP  overlapping recorder downloads (no older boot with >= 3000 B of log)")
    # clickjacking: no response may be framed by another page
    for m, path, hd in (("GET", "/", None), ("GET", "/api/info", None), ("GET", "/nonexistent", None),
                        ("GET", "/api/info", {"Host": "evil.example"})):
        s, h, _ = req(ip, m, path, headers=hd)
        rep.check(f"{m} {path} ({s}): X-Frame-Options DENY + CSP frame-ancestors 'none'",
                  h.get("x-frame-options") == "DENY"
                  and h.get("content-security-policy", "").startswith("frame-ancestors 'none'"),
                  f"{h.get('x-frame-options')} / {h.get('content-security-policy')}")


def tapster_pins_safe(p):
    """No touch, no button pressed, nothing driven high (tapster /api/info app.pins).
    At rest only: during a pulse the pulse pad reads low with the level-converter
    wiring (out 1, level 0), which is expected and not checked."""
    return (p.get("pulse", {}).get("driven") is True and p["pulse"].get("out") == 0 and p["pulse"].get("level") == 0
            and p.get("probe", {}).get("driven") is True and p["probe"].get("out") == 0 and p["probe"].get("level") == 0
            and p.get("on") == "released" and p.get("play") == "released")


class TapsterHid:
    """Minimal tapster protocol client on /dev/hidrawN (root): 64-byte reports
    of 8-byte messages [op, seq, args...]; responses are op | 0x80."""

    def __init__(self, path):
        self.fd = os.open(path, os.O_RDWR | os.O_NONBLOCK)
        self.seq = 0x40
        self.last = b""          # the last matched response, 8 bytes
        self.events = []         # every other message read (events, stray responses)

    def close(self):
        os.close(self.fd)

    def cmd(self, op, args=b"", timeout=1.0):
        """Send one command, return its response status byte (None on timeout)."""
        self.seq = (self.seq + 1) & 0xFF
        m = bytes([op, self.seq]) + bytes(args)
        os.write(self.fd, b"\x00" + m.ljust(64, b"\x00"))      # report id 0 + 64 bytes
        end = time.time() + timeout
        while time.time() < end:
            r, _, _ = select.select([self.fd], [], [], 0.05)
            if not r:
                continue
            rep = os.read(self.fd, 64)
            found = None
            for k in range(0, len(rep) - 7, 8):
                msg = rep[k:k + 8]
                if found is None and msg[0] == (op | 0x80) and msg[1] == self.seq:
                    found, self.last = msg[2], msg
                elif msg[0]:
                    self.events.append(msg)
            if found is not None:
                return found
        return None

    def drain(self, timeout=0.2):
        """Read whatever arrives for timeout s into self.events."""
        end = time.time() + timeout
        while time.time() < end:
            r, _, _ = select.select([self.fd], [], [], 0.02)
            if r:
                rep = os.read(self.fd, 64)
                self.events += [rep[k:k + 8] for k in range(0, len(rep) - 7, 8) if rep[k]]


TP_OK, TP_UNSUPPORTED, TP_BUSY = 0, 2, 3
TP_CMD_PULSE, TP_CMD_ABORT = 0x20, 0x21
TP_CMD_GET_STATUS, TP_CMD_SET_EVENTS, TP_CMD_SET_HOST_TIMEOUT = 0x02, 0x04, 0x06
TP_CMD_BOOTLOADER, TP_BOOTLOADER_MAGIC = 0x3F, 0x54415053
TP_EV_SAFETY, TP_SAFETY_USB, TP_SAFETY_HOST_TIMEOUT = 0xC4, 2, 4


def tapster_hidraw(info):
    """/dev/hidrawN of a tapster device's HID interface, or None."""
    dev = usb_sysfs_dev(info.get("uid", ""))
    if not dev:
        return None
    base = os.path.join(dev, os.path.basename(dev) + ":1.2")
    nodes = glob.glob(base + "/*/hidraw/hidraw*") or glob.glob(base + "/hidraw/hidraw*")
    return "/dev/" + os.path.basename(nodes[0]) if nodes else None


def release_device(ip, token, hidraw=None, quiet=False):
    """Stop anything this run may have started: the running job (any app),
    then for tapster every HID-side train, held line or init (ABORT, all
    tips), and check the tip is released. Never raises. True if released."""
    def say(m):
        if not quiet:
            print("  SAFE  " + m)
    try:
        req(ip, "POST", "/api/job/cancel", headers={TOKEN_HEADER: token} if token else None, timeout=3)
    except Exception as e:  # noqa: BLE001: best effort, keep going
        say(f"job cancel failed: {e}")
    if hidraw:
        try:
            h = TapsterHid(hidraw)
            try:
                st = h.cmd(TP_CMD_ABORT, b"\x00")
            finally:
                h.close()
            if st != TP_OK:
                say(f"HID ABORT answered {st}")
        except OSError as e:
            say(f"HID ABORT not sent ({e})")
    try:
        a = get_info(ip).get("app", {})
    except Exception as e:  # noqa: BLE001
        print(f"  WARN  could not read /api/info after the release: {e}: CHECK THE TIP BY HAND")
        return False
    if a.get("name") != "tapster" and "owner" not in a:
        say("job cancelled (no tip on this app)")
        return True
    p = a.get("pins", {}).get("pulse", {})
    ok = a.get("owner") == "none" and a.get("active") is False and p.get("out") == 0
    if ok:
        say("tip released (owner none, pulse out 0)")
    else:
        print(f"  WARN  tip NOT released: owner {a.get('owner')} active {a.get('active')} "
              f"pulse out {p.get('out')}: run 'tapsterctl abort' or unplug the dongle")
    return ok


def hid_timeout_off(hidraw):
    """SET_HOST_TIMEOUT 0 (run-until-abort, the old behaviour). A tool killed
    earlier leaves its timeout set on purpose, and that would end the endless
    HID trains of these tests early. Returns (status, timeout now in force);
    (UNSUPPORTED, 0) on firmware without the keep-alive."""
    h = TapsterHid(hidraw)
    try:
        st = h.cmd(TP_CMD_SET_HOST_TIMEOUT, (0).to_bytes(2, "little"))
        if st == TP_UNSUPPORTED:                                 # no keep-alive: nothing to switch off
            return st, 0
        return st, (int.from_bytes(h.last[3:5], "little") if st is not None else None)
    finally:
        h.close()


class tip_guard:
    """with tip_guard(ip, token, hidraw): ...  releases the tip when the block
    ends, however it ends (a failed check, an exception, Ctrl-C)."""

    def __init__(self, ip, token, hidraw):
        self.args = (ip, token, hidraw)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        release_device(*self.args, quiet=exc[0] is None)
        return False


def test_tapster(rep, ip, info, token=None, live_tip=False):
    """tapster: state in /api/info, the HID interface next to NCM, the web
    actions (tap, repeat, stop; arm/disarm only with a tip: not run here) and
    one owner at a time between web and HID. The full protocol is tested with
    the tapster host tool (plan 8)."""
    rep.section("tapster (HID function, state in /api/info)")
    a = info.get("app", {})
    rep.check("pulse timer claimed, one tip, nothing driven at rest",
              a.get("alarm_ok") is True and a.get("tips") == 1 and a.get("active") is False
              and a.get("busy") == 0, json.dumps({k: a.get(k) for k in ("alarm_ok", "tips", "active", "busy")}))
    rep.check("pins safe at rest (read back): pulse and probe driven low, ON and PLAY released",
              tapster_pins_safe(a.get("pins", {})), json.dumps(a.get("pins")))
    dev = usb_sysfs_dev(info["uid"])
    if not dev:
        print("  INFO  USB device not found in sysfs: HID interface check skipped")
        return
    base = os.path.join(dev, os.path.basename(dev) + ":1.")
    def itf(n, f):
        try:
            return open(base + f"{n}/{f}").read().strip()
        except OSError:
            return None
    rep.check("interface 2 is HID (class 03), bound by usbhid; NCM still on 0-1",
              itf(2, "bInterfaceClass") == "03" and itf(0, "bInterfaceSubClass") == "0d"
              and os.path.basename(os.path.realpath(base + "2/driver")) == "usbhid",
              f"itf0 sub {itf(0, 'bInterfaceSubClass')} itf2 class {itf(2, 'bInterfaceClass')}")
    hidraw = glob.glob(base + "2/*/hidraw/hidraw*") or glob.glob(base + "2/hidraw/hidraw*")
    rep.check("hidraw node for the tapster interface", bool(hidraw),
              os.path.basename(hidraw[0]) if hidraw else "none")
    s, _, b = req(ip, "GET", "/api/info")
    j = json.loads(b) if s == 200 else {}
    rep.check("USB event latency in /api/info", "usb_evt_lat_max_us" in j and len(j.get("usb_evt_lat_hist", [])) == 4,
              f"max {j.get('usb_evt_lat_max_us')} us, hist {j.get('usb_evt_lat_hist')}")
    if token:
        test_tapster_web(rep, ip, token, "/dev/" + os.path.basename(hidraw[0]) if hidraw else None, live_tip, dev)


LIVE_TIP_PLAN = """\
  LIVE TIP: this run taps the panel through the armed tip:
    web:  1 x 30 ms; 5 x 20 ms every 100 ms; an endless 20 ms / 100 ms train
          stopped by max_s after 1 s; an endless 20 ms / 40 ms train cancelled
          after ~0.3 s (a second start and a HID PULSE are refused meanwhile)
    HID:  an endless 10 ms / 40 ms train for ~0.2 s, then ABORT; host keep-alive:
          an endless 20 ms / 100 ms train left to time out (~0.3 s), then one
          kept alive for 1.5 s, then ABORT
  It never presses ON or PLAY (no arm, no disarm). Ctrl-C at any time releases
  the tip. Starting in 5 s."""


def test_tapster_web(rep, ip, token, hidraw, live_tip=False, dev=None):
    """Web actions and web/HID ownership. Pulse tests run only when they cannot
    touch a panel by surprise: with the tip not playing (unarmed=1: the line
    toggles, the clicker is off), or with --live-tip on an armed tip, after
    printing what will happen. Arm and disarm (button presses) never run."""
    T = {TOKEN_HEADER: token, "Content-Type": "application/x-www-form-urlencoded"}
    alive = bool(get_info(ip)["app"].get("alive", 0) & 1)
    mode = "live tip (armed): taps the panel" if live_tip else "tip not playing: pulse line only"
    rep.section(f"tapster web actions ({mode}; no arm/disarm)")

    def start(action, params=""):
        s, _, b = req(ip, "POST", f"/api/action/{action}", headers=T, body=params.encode())
        return s, (json.loads(b) if b.startswith(b"{") else {})

    def pulse(action, params):
        """tap/repeat: unarmed=1 unless this is a live-tip run"""
        return start(action, params + ("" if live_tip else "&unarmed=1"))

    def app():
        return get_info(ip)["app"]

    s, _, b = req(ip, "GET", "/api/actions")
    ids = {a["id"] for a in json.loads(b).get("actions", [])} if s == 200 else set()
    rep.check("actions tapster.tap, .repeat, .arm, .disarm listed",
              {"tapster.tap", "tapster.repeat", "tapster.arm", "tapster.disarm"} <= ids, ", ".join(sorted(ids)))
    s, _, _ = req(ip, "POST", "/api/action/tapster.tap", body=b"width_ms=30",
                  headers={"Content-Type": "application/x-www-form-urlencoded"})
    rep.check("tapster.tap without token -> 403", s == 403, str(s))
    bad = [("tapster.tap", "width_ms=abc"), ("tapster.tap", "width_ms=0"), ("tapster.tap", "width_ms=6553.6"),
           ("tapster.tap", "width_ms=20.55"), ("tapster.repeat", "width_ms=50&period_ms=50"),
           ("tapster.repeat", "width_ms=20&period_ms=100&count=256"),
           ("tapster.tap", "width_ms=429496730"),                   # wrapped to 0.4 ms by a 32-bit * 10
           ("tapster.tap", "width_ms=-5"), ("tapster.tap", "width_ms=+5"), ("tapster.tap", "width_ms=5."),
           ("tapster.repeat", "width_ms=20&period_ms=100&count=0000000000000000005"),  # truncated: "000..." = 0
           ("tapster.repeat", "width_ms=20&period_ms=100&count=4294967296"),
           ("tapster.repeat", "width_ms=20&period_ms=100&count=0&max_s=0"),
           ("tapster.repeat", "width_ms=20&period_ms=100&count=0&max_s=601")]
    got = [start(a, p)[0] for a, p in bad]
    rep.check("bad parameters -> 400 (width, period <= width, count, 0.1 ms steps, overflow, truncation, max_s)",
              got == [400] * len(bad), str(got))
    a = app()
    rep.check("nothing started by the refused requests", a.get("owner") == "none" and a.get("active") is False,
              f"owner {a.get('owner')}")
    got = [start(a_, p)[0] for a_, p in [("tapster.tap", "width_ms=30&unarmed=2"),
                                         ("tapster.tap", "width_ms=30&unarmed=0000000000000001")]]
    rep.check("bad unarmed -> 400 (also when too long for the buffer)", got == [400, 400], str(got))
    if alive and not live_tip:
        print("  SKIP  the tip is armed and playing: the pulse tests would tap the panel. Disarm it,\n"
              "        or run with --live-tip to tap it on purpose.")
        return
    if live_tip and not alive:
        rep.check("--live-tip needs an armed tip (arm it on the page or with 'tapsterctl init')", False,
                  "tip not alive")
        return
    if live_tip:
        print(LIVE_TIP_PLAN)
        time.sleep(5)
        print("  INFO  tip is alive (armed): the 'not armed' refusal is not tested")
    else:
        s, j = start("tapster.tap", "width_ms=30")
        s2, j2 = start("tapster.repeat", "width_ms=20&period_ms=100&count=5")
        rep.check("tip not playing (readback idle): tap and repeat -> 409 'tip not armed', nothing driven",
                  s == 409 and s2 == 409 and "not armed" in j.get("why", "") and "not armed" in j2.get("why", "")
                  and app().get("active") is False, f"{s} {j.get('why')!r}, {s2}")

    with tip_guard(ip, token, hidraw):
        if hidraw:
            st, v = hid_timeout_off(hidraw)
            rep.check("HID host keep-alive switched off before the HID trains (a killed tool may have left it on)",
                      st in (TP_OK, TP_UNSUPPORTED) and v == 0, f"status {st}, timeout {v}")
        s, j = pulse("tapster.tap", "width_ms=30")
        jr = wait_job(ip, j.get("job"), 5) if s == 200 else {}
        a = app()
        rep.check("tap 30 ms: job PASS, measured width 30 ms +-100 us, 1 pulse",
                  jr.get("pass") is True and abs(a.get("last_width_us", 0) - 30000) <= 100 and a.get("pulses") == 1,
                  f"{jr.get('message')}, last_width_us {a.get('last_width_us')}")

        t0 = time.time()
        s, j = pulse("tapster.repeat", "width_ms=20&period_ms=100&count=5")
        jr = wait_job(ip, j.get("job"), 5) if s == 200 else {}
        dt = time.time() - t0
        a = app()
        rep.check("repeat 5 x 20 ms / 100 ms: ends by itself, PASS, 5 pulses, width 20 ms +-100 us",
                  jr.get("pass") is True and a.get("pulses") == 5 and abs(a.get("last_width_us", 0) - 20000) <= 100
                  and 0.42 <= dt < 2.0, f"{jr.get('message')} in {dt:.2f} s")
        rep.check("after the train: nobody owns the tip, pins safe",
                  a.get("owner") == "none" and a.get("active") is False and tapster_pins_safe(a.get("pins", {})),
                  f"owner {a.get('owner')}")

        t0 = time.time()
        s, j = pulse("tapster.repeat", "width_ms=20&period_ms=100&count=0&max_s=1")
        jr = wait_job(ip, j.get("job"), 5) if s == 200 else {}
        dt = time.time() - t0
        a = app()
        rep.check("endless train with max_s=1 stops by itself after 1 s, PASS, tip released",
                  jr.get("pass") is True and "limit" in (jr.get("message") or "") and 0.9 <= dt < 2.0
                  and a.get("owner") == "none" and tapster_pins_safe(a.get("pins", {})),
                  f"{jr.get('message')} in {dt:.2f} s")

        s, j = pulse("tapster.repeat", "width_ms=20&period_ms=40&count=0")
        time.sleep(0.3)
        a = app()
        running = s == 200 and a.get("owner") == "web" and a.get("active") is True
        s2, j2 = pulse("tapster.tap", "width_ms=30")
        rep.check("endless train running, owned by web; a second start -> 409 (one job)",
                  running and s2 == 409, f"owner {a.get('owner')}, second start {s2}")
        if hidraw:
            h = TapsterHid(hidraw)
            try:
                one = bytes([0x01]) + (100).to_bytes(2, "little") + (0).to_bytes(2, "little") + bytes([1])
                st_p = h.cmd(TP_CMD_PULSE, one)
                st_a = h.cmd(TP_CMD_ABORT, b"\x00")
                rep.check("HID PULSE and ABORT during the web train -> TP_BUSY", st_p == TP_BUSY and st_a == TP_BUSY,
                          f"PULSE {st_p}, ABORT {st_a}")
            finally:
                h.close()
        s, _, _ = req(ip, "POST", "/api/job/cancel", headers=T)
        a = app()
        jr = wait_job(ip, j.get("job"), 3)
        p = a.get("pins", {}).get("pulse", {})
        rep.check("cancel: tip released at once (next /api/info: not active, pulse out 0), job failed 'cancelled'",
                  a.get("active") is False and p.get("out") == 0 and jr.get("pass") is False
                  and "cancel" in (jr.get("message") or ""), f"active {a.get('active')} out {p.get('out')}, {jr.get('message')}")

        if hidraw:
            h = TapsterHid(hidraw)
            try:
                train = bytes([0x01]) + (100).to_bytes(2, "little") + (400).to_bytes(2, "little") + bytes([0])
                st = h.cmd(TP_CMD_PULSE, train)                       # HID endless train: 10 ms every 40 ms
                time.sleep(0.2)
                a = app()
                s, _ = pulse("tapster.tap", "width_ms=30")
                rep.check("HID train running: owner hid, web tap -> 409",
                          st == TP_OK and a.get("owner") == "hid" and s == 409, f"HID PULSE {st}, owner {a.get('owner')}, web {s}")
                st = h.cmd(TP_CMD_ABORT, b"\x00")
                time.sleep(0.1)
                a = app()
                rep.check("HID ABORT releases; owner none", st == TP_OK and a.get("owner") == "none"
                          and tapster_pins_safe(a.get("pins", {})), f"ABORT {st}, owner {a.get('owner')}")
            finally:
                h.cmd(TP_CMD_ABORT, b"\x00")         # the HID train must not outlive this block
                h.close()
        if hidraw:
            test_tapster_keepalive(rep, ip, hidraw, dev)
    print("  INFO  tapster.arm / tapster.disarm not run (they press the clicker's buttons: bench procedure)")


def test_tapster_keepalive(rep, ip, hidraw, dev):
    """HID host keep-alive (SET_HOST_TIMEOUT, protocol 0.2). Called inside the
    caller's tip_guard. USB autosuspend is held off meanwhile: a suspend would
    also stop the endless train and hide whether the timeout did it."""
    rep.section("tapster HID host keep-alive (SET_HOST_TIMEOUT)")
    ctl = os.path.join(dev, "power", "control") if dev else None
    old_ctl = None
    try:
        old_ctl = open(ctl).read().strip()
        with open(ctl, "w") as f:
            f.write("on")
    except (OSError, TypeError):
        print("  INFO  USB power/control not writable: autosuspend not held off")
    h = TapsterHid(hidraw)
    train = bytes([0x01]) + (200).to_bytes(2, "little") + (1000).to_bytes(2, "little") + bytes([0])
    try:
        h.cmd(TP_CMD_SET_EVENTS, (0x001F).to_bytes(2, "little"))       # all events (the default)
        st = h.cmd(TP_CMD_SET_HOST_TIMEOUT, (0).to_bytes(2, "little"))       # explicitly off first
        st2 = h.cmd(TP_CMD_SET_HOST_TIMEOUT, (0xFFFF).to_bytes(2, "little"))  # out of range: reads it
        v0 = int.from_bytes(h.last[3:5], "little") if st == TP_OK and st2 == 1 else None
        bad = [h.cmd(TP_CMD_SET_HOST_TIMEOUT, x.to_bytes(2, "little")) for x in (199, 60001)]
        st = h.cmd(TP_CMD_SET_HOST_TIMEOUT, (300).to_bytes(2, "little"))
        v = int.from_bytes(h.last[3:5], "little") if st == TP_OK else None
        rep.check("SET_HOST_TIMEOUT: 0 accepted (off; 0xFFFF -> BAD_ARG with the value), 199 and 60001 -> BAD_ARG, "
                  "300 accepted",
                  v0 == 0 and bad == [1, 1] and v == 300, f"query {v0}, bad {bad}, set {st}/{v}")

        # endless train, then silence: released by the timeout, not by a suspend
        h.events.clear()
        st = h.cmd(TP_CMD_PULSE, train)
        t0 = time.time()
        released = None
        while time.time() - t0 < 1.5:
            if get_info(ip)["app"].get("owner") == "none":
                released = time.time() - t0
                break
            time.sleep(0.02)
        h.drain(0.2)
        why = [e[3] for e in h.events if e[0] == TP_EV_SAFETY]
        a = get_info(ip)["app"]
        runtime = None
        try:
            runtime = open(os.path.join(dev, "power", "runtime_status")).read().strip()
        except (OSError, TypeError):
            pass
        rep.check("silent host: endless train released after 300-500 ms, SAFETY reason HOST_TIMEOUT (not USB), "
                  "device stayed active",
                  st == TP_OK and released is not None and 0.28 <= released <= 0.5 and TP_SAFETY_HOST_TIMEOUT in why
                  and TP_SAFETY_USB not in why and runtime in (None, "active") and tapster_pins_safe(a.get("pins", {})),
                  f"released after {released if released is None else round(released, 3)} s, safety {why}, "
                  f"runtime {runtime}, host_timeouts {a.get('host_timeouts')}")

        # keep-alives every 100 ms: keeps running
        h.events.clear()
        st = h.cmd(TP_CMD_PULSE, train)
        for _ in range(15):
            time.sleep(0.1)
            h.cmd(TP_CMD_GET_STATUS)
        a = get_info(ip)["app"]
        why = [e[3] for e in h.events if e[0] == TP_EV_SAFETY]
        rep.check("keep-alive every 100 ms for 1.5 s: train still running (owner hid), no SAFETY",
                  st == TP_OK and a.get("owner") == "hid" and a.get("active") is True and not why,
                  f"owner {a.get('owner')}, safety {why}")
        st = h.cmd(TP_CMD_ABORT, b"\x00")
        time.sleep(0.05)
        rep.check("ABORT releases", st == TP_OK and get_info(ip)["app"].get("owner") == "none", str(st))
    finally:
        h.cmd(TP_CMD_ABORT, b"\x00")
        h.cmd(TP_CMD_SET_HOST_TIMEOUT, (0).to_bytes(2, "little"))     # off again: the default
        h.close()
        if old_ctl:
            try:
                with open(ctl, "w") as f:
                    f.write(old_ctl)
            except OSError:
                pass


def test_wsled(rep, ip, token):
    """wsled: LED state through its actions (the LEDs themselves are not observed)."""
    rep.section("wsled (actions, state in /api/info)")
    T = {TOKEN_HEADER: token}
    s, _, b = req(ip, "GET", "/api/actions")
    acts = {a["id"]: a for a in json.loads(b).get("actions", [])} if s == 200 else {}
    rep.check("GET /api/actions lists wsled.set and wsled.off (no flags)",
              acts.get("wsled.set", {}).get("flags") == [] and acts.get("wsled.off", {}).get("flags") == [],
              ", ".join(acts))
    s, _, _ = req(ip, "POST", "/api/action/wsled.set?color=ff0000")
    rep.check("wsled.set without token -> 403", s == 403, str(s))

    def start(params):
        s, _, b = req(ip, "POST", "/api/action/wsled.set", headers=dict(T, **{
            "Content-Type": "application/x-www-form-urlencoded"}), body=params.encode())
        j = json.loads(b) if b.startswith(b"{") else {}
        return s, (wait_job(ip, j.get("job"), 5) if s == 200 else {})

    s, j = start("color=00ff00&brightness=255&pattern=solid&count=1&period=2000")
    a = get_info(ip)["app"]
    rep.check("set solid 00ff00 at 255: job PASS, state and pixel 0 match", s == 200 and j.get("pass") is True
              and a["on"] and a["color"] == "00ff00" and a["pattern"] == "solid" and a["pixels"] == ["00ff00"],
              f"{s} {j.get('message')} | {a.get('pixels')}")
    s, j = start("brightness=128")
    a = get_info(ip)["app"]
    rep.check("brightness 128 scales the frame (00ff00 -> 008000), other values kept",
              s == 200 and a["pixels"] == ["008000"] and a["color"] == "00ff00", str(a.get("pixels")))
    bad = ["color=zzzzzz", "color=12345", "brightness=256", "pattern=sparkle", "period=10",
           f"count={a['max_leds'] + 1}", "count=0"]
    res = [start(p)[0] for p in bad]
    a2 = get_info(ip)["app"]
    rep.check("bad parameters -> 400 each, state unchanged", res == [400] * len(bad)
              and a2["pixels"] == ["008000"] and a2["brightness"] == 128, f"{res}")
    s, j = start(f"pattern=rainbow&period=1000&brightness=255&count={a['max_leds']}")
    f0, px0 = a2["frames"], get_info(ip)["app"]["pixels"]
    time.sleep(0.35)
    a3 = get_info(ip)["app"]
    rep.check("rainbow: frames advance (~50/s), the colour changes",
              s == 200 and a3["frames"] - f0 >= 10 and a3["pixels"] != px0,
              f"frames +{a3['frames'] - f0}, {px0[:1]} -> {a3['pixels'][:1]}")
    rep.check(f"count = max_leds ({a['max_leds']}): pixels reported for min(8, max)",
              len(a3["pixels"]) == min(8, a["max_leds"]) and a3["count"] == a["max_leds"], str(len(a3["pixels"])))
    if a["strip_pin"] >= 0:
        rep.check(f"strip output on GP{a['strip_pin']} started", a["strip_ok"] is True, str(a["strip_ok"]))
    s, _, b = req(ip, "POST", "/api/action/wsled.off", headers=T)
    j = wait_job(ip, json.loads(b).get("job"), 5) if s == 200 else {}
    a4 = get_info(ip)["app"]
    rep.check("wsled.off: PASS, off, no pixels", j.get("pass") is True and not a4["on"] and a4["pixels"] == [],
              f"{j.get('message')} {a4['on']}")
    s, _, b = req(ip, "GET", "/api/job")
    rep.check("the result stays in /api/job", json.loads(b).get("message") == "off", b[:80].decode(errors="replace"))


# ---------------------------------------------------------------- can: the view

def can_view_decode(p):
    """one can.frames batch (apps/can/can_view.h, after the channel tag):
    (flags, [(t_us, id, ext, rtr, tx, dlc, data)])"""
    typ, flags, count, t_hi = struct.unpack_from("<BBHI", p, 0)
    if typ != 1:
        raise ValueError(f"batch type {typ}")
    out, o, lo0 = [], 8, None
    for _ in range(count):
        lo, idf, dlc = struct.unpack_from("<IIB", p, o)
        lo0 = lo if lo0 is None else lo0
        rtr = bool(idf >> 29 & 1)
        n = 0 if rtr else dlc
        if dlc > 8 or o + 9 + n > len(p):
            raise ValueError("frame past the end")
        out.append(((t_hi + (lo < lo0)) << 32 | lo, idf & 0x1FFFFFFF, bool(idf >> 30 & 1), rtr, bool(idf >> 31),
                    dlc, bytes(p[o + 9:o + 9 + n])))
        o += 9 + n
    if o != len(p):
        raise ValueError(f"{len(p) - o} bytes after the frames")
    return flags, out


class CanView:
    """a WebSocket client subscribed to can.frames: frames and status lines"""

    def __init__(self, ip, token, rcvbuf=None):
        self.ws = wsclient.WsClient(ip, token, rcvbuf=rcvbuf)
        hello = self.ws.recv_control()
        self.ch = ws_ch(hello, "can.frames")
        self.ws.control({"sub": "can.frames"})
        self.sub = self.ws.recv_control()
        self.frames, self.status, self.flags, self.bad = [], [], 0, 0

    def pump(self, secs, until=None):
        """read for secs (or until until() is true)"""
        t_end = time.monotonic() + secs
        while time.monotonic() < t_end and not (until and until()):
            try:
                c, text, p = self.ws.recv(min(0.2, max(0.001, t_end - time.monotonic())))
            except socket.timeout:
                continue
            if c != self.ch:
                continue
            if text:
                self.status.append(json.loads(p))
                continue
            try:
                fl, fr = can_view_decode(p)
                self.flags |= fl
                self.frames += fr
            except (ValueError, struct.error):
                self.bad += 1


def slcan_line(fr):
    """(id, ext, rtr, dlc, data) as an slcan command / line"""
    i, ext, rtr, dlc, data = fr
    c = ("R" if rtr else "T") if ext else ("r" if rtr else "t")
    return c + (f"{i:08X}" if ext else f"{i:03X}") + str(dlc) + ("" if rtr else data.hex().upper())


def test_page_can(rep, ip, info, token):
    """The can page in headless Chromium: the live view (by ID and trace),
    losses shown, redraw rate, pause and filter, the slcan-owner state, the
    listen-only note, a stale picture after the stream moved away. Loopback
    only. Runs before test_can: its slcan socket is closed by this side first,
    so that switching slcan off leaves no TIME_WAIT on the device (see the
    raw TCP services in architecture.md)."""
    rep.section("can page: live view in headless Chromium (can.frames)")
    b = Browser.start()
    if b is None:
        print("  SKIP  can page checks (no headless Chromium on this PC)")
        return
    T = {TOKEN_HEADER: token, "Content-Type": "application/x-www-form-urlencoded"}

    def act(aid, params):
        s, _, body = req(ip, "POST", f"/api/action/{aid}", headers=T, body=params.encode())
        j = json.loads(body) if body.startswith(b"{") else {}
        return wait_job(ip, j.get("job"), 5) if s == 200 else (s, j)

    app = lambda: get_info(ip)["app"]                       # noqa: E731
    P = "canPage"
    sl = None

    def frames_reach(n, secs=15):
        """read (and drop) slcan's answers until the page counts n frames"""
        t_end = time.monotonic() + secs
        while time.monotonic() < t_end:
            try:
                sl.recv(65536)
            except socket.timeout:
                pass
            if b.js(f"{P}.view.frames") >= n:
                return True
        return False
    try:
        act("can.bus", "mode=closed")
        if not app()["slcan_on"]:
            act("can.slcan", "on=1")
            time.sleep(0.3)
        b.call("Page.navigate", url=f"http://{ip}/")
        rep.check("the page opens the stream and subscribes to can.frames",
                  b.wait(f"window.{P} && {P}.sub === true", 20) is True, f"errors {b.errors()[:2]}")
        act("can.bus", "mode=loopback&bitrate=500000")
        sl = socket.create_connection((ip, 3333), timeout=0.5)
        f0, d0 = b.js(f"{P}.view.frames"), app()["view_frames"]
        lines = [f"t{0x100 + k % 5:03X}8{k:016X}" for k in range(300)] + ["T18DAF1103AABBCC", "r7DF0"]
        sl.sendall(("\r".join(lines) + "\r").encode())
        got = b.wait(f"{P}.view.frames >= {f0 + 604} && {P}.view.frames", 10)
        time.sleep(0.5)
        f1, d1 = b.js(f"{P}.view.frames"), app()["view_frames"]
        rep.check("302 frames in loopback: the page counts each twice (TX and RX), as the device's view_frames",
                  got and f1 - f0 == 604 and d1 - d0 == 604, f"page +{f1 - f0}, device +{d1 - d0}")
        rows = b.js("JSON.stringify(Array.from(document.querySelectorAll('#c_ids tbody tr'))"
                    ".map((tr) => Array.from(tr.cells).map((c) => c.textContent)))")
        rows = json.loads(rows)
        r100 = [r for r in rows if r[0] == "100" and r[1] == "RX"]
        rep.check("by ID: one row per ID and direction (14), with count, DLC, last data and an RTR row",
                  len(rows) == 14 and r100 and r100[0][2] == "60" and r100[0][5] == "8"
                  and any(r[0] == "18DAF110" and r[6] == "AA BB CC" for r in rows)
                  and any(r[0] == "7DF" and r[6] == "RTR" for r in rows), f"{len(rows)} rows, 100 RX {r100[:1]}")
        loss = b.js("document.getElementById('c_loss').textContent + ' | ' + "
                    "document.getElementById('c_losshint').textContent")
        rep.check("losses are shown, and that slcan is not affected", "lost in the view" in loss
                  and "slcan" in loss, loss[:100])

        # redraws: at most 10 a second under a burst
        dr0, t0, n0 = b.js(f"{P}.draws"), time.monotonic(), b.js(f"{P}.view.frames")
        sl.sendall(("".join(f"t1238{k:016X}\r" for k in range(3000))).encode())
        burst = frames_reach(n0 + 6000)
        time.sleep(0.5)
        dr1, t1 = b.js(f"{P}.draws"), time.monotonic()
        rate = (dr1 - dr0) / (t1 - t0)
        rep.check("a burst of 3000 frames: the page redraws at most 10 times a second",
                  burst and 0 < rate <= 10.5, f"{dr1 - dr0} redraws in {t1 - t0:.1f} s")

        # trace: newest first, pause holds the picture but counts, filter
        b.js("document.getElementById('c_tab_trace').click()")
        top = b.wait("document.getElementById('c_trace').textContent.split('\\n')[0]", 5) or ""
        rep.check("trace: newest first", " 123 " in top and top.endswith("0B B7"), top)
        b.js("document.getElementById('c_pause').click()")
        time.sleep(0.3)
        before = b.js("document.getElementById('c_trace').textContent")
        n1 = b.js(f"{P}.view.frames")
        sl.sendall(("".join(f"t2228{k:016X}\r" for k in range(20))).encode())
        frames_reach(n1 + 40)
        time.sleep(0.3)
        after = b.js("document.getElementById('c_trace').textContent")
        info_t = b.js("document.getElementById('c_trinfo').textContent")
        rep.check("pause: the trace stays as it was, the new frames are counted and the page says so",
                  before == after and "40 more frames came" in info_t and before.count("\n") == 4999,
                  info_t[:120])
        b.js("document.getElementById('c_pause').click()")      # resume
        b.js("{ const f = document.getElementById('c_filter'); f.value = '222'; "
             "f.dispatchEvent(new Event('input')); }")
        time.sleep(0.3)
        flt = b.js("document.getElementById('c_trace').textContent")
        b.js("{ const f = document.getElementById('c_filter'); f.value = '12G'; f.dispatchEvent(new Event('input')); }")
        bad = b.js("document.getElementById('c_filter').classList.contains('invalid')")
        b.js("{ const f = document.getElementById('c_filter'); f.value = ''; f.dispatchEvent(new Event('input')); }")
        rep.check("filter by ID: only those frames (20 sent, 40 shown); a filter that is not hex is marked",
                  all(" 222 " in x for x in flt.split("\n")) and flt.count("\n") == 39 and bad, flt[:80])
        b.js("document.getElementById('c_tab_ids').click()")

        # slcan owns the bus: no Open/Close, the way out instead
        r = slcan_cmd(sl, "S6\rO\r", 2)
        own = b.wait("!document.getElementById('c_owner').hidden && document.getElementById('c_btns').hidden", 10)
        slcan_cmd(sl, "C\r", 1)
        back = b.wait("document.getElementById('c_owner').hidden && !document.getElementById('c_btns').hidden", 10)
        rep.check("slcan opens the bus: the page offers 'turn slcan off' instead of Open/Close, and back after C",
                  r == b"\r\r" and own is True and back is True, repr(r))
        act("can.bus", "mode=listen&bitrate=500000")
        rep.check("listen-only: the page says sent frames are not shown",
                  b.wait("!document.getElementById('c_lonote').hidden", 10) is True)
        act("can.bus", "mode=closed")

        # the stream moves to another client: the picture stays, marked stale
        other = CanView(ip, token)
        stale = b.wait("document.getElementById('c_view').classList.contains('stale') && "
                       "!document.getElementById('c_stale').hidden && "
                       f"{P}.stream.state === 'taken' && document.getElementById('c_ids').tBodies[0].rows.length", 10)
        other.ws.close()
        rep.check("the stream taken by another client: the last picture kept, marked stale",
                  bool(stale) and stale >= 14, f"rows kept: {stale}")
        rep.check("no script errors on the can page", not b.errors(), "; ".join(b.errors())[:200])
    except Exception as e:                                      # noqa: BLE001
        rep.check("can page checks ran", False, repr(e))
    finally:
        if sl:
            sl.close()                                          # this side closes first (no TIME_WAIT there)
            time.sleep(0.5)
        act("can.bus", "mode=closed")
        act("can.slcan", "on=0")
        b.close()


def slcan_cmd(sl, cmds, want, secs=2.0):
    """send slcan commands on an open socket; skip frames and acks, return the
    first want CR/BEL answers"""
    sl.sendall(cmds.encode())
    got, t_end = b"", time.monotonic() + secs
    buf = b""
    while time.monotonic() < t_end and len(got) < want:
        try:
            buf += sl.recv(65536)
        except socket.timeout:
            continue
        while buf:
            i = min([x for x in (buf.find(b"\r"), buf.find(b"\a")) if x >= 0], default=-1)
            if i < 0:
                break
            line, buf = buf[:i + 1], buf[i + 1:]
            if line in (b"\r", b"\a"):
                got += line
    return got


def test_can(rep, ip, info, token):
    """can: the view channel (can.frames) with TX confirmation, and who owns
    the bus (slcan wins). Loopback and an idle bus only: no second node
    needed, nothing is sent on the wire."""
    rep.section("can: view (can.frames), TX confirmation, bus ownership")
    T = {TOKEN_HEADER: token, "Content-Type": "application/x-www-form-urlencoded"}

    def act(aid, params):
        s, _, b = req(ip, "POST", f"/api/action/{aid}", headers=T, body=params.encode())
        j = json.loads(b) if b.startswith(b"{") else {}
        if s == 200:
            j = wait_job(ip, j.get("job"), 5)
        return s, j

    app = lambda: get_info(ip)["app"]                       # noqa: E731
    if "view_frames" not in app():
        print("  SKIP  can view checks (older firmware)")
        return
    sl = None

    def slcan(cmds, want=None, secs=1.0):
        """send slcan commands; the answer bytes (until want of them, or secs)"""
        sl.sendall(cmds.encode())
        got, t_end = b"", time.monotonic() + secs
        while time.monotonic() < t_end and (want is None or len(got) < want):
            try:
                b = sl.recv(65536)
                if not b:
                    break
                got += b
            except socket.timeout:
                pass
        return got

    try:
        act("can.bus", "mode=closed")
        s, j = act("can.slcan", "on=1")
        sl = socket.create_connection((ip, 3333), timeout=0.3)
        v = CanView(ip, token)
        v.pump(1.5, lambda: v.status)
        st = v.status[0] if v.status else {}
        rep.check("subscribe to can.frames: ok, and a status line (text JSON) within the second",
                  v.sub.get("ok") is True and st.get("type") == "status" and st.get("bus") == "closed"
                  and app()["view_subscribed"] is True, f"{v.sub} {json.dumps(st)[:120]}")

        # loopback by the page; slcan sends: the view gets every frame twice
        s, j = act("can.bus", "mode=loopback&bitrate=500000")
        a0 = app()
        rnd = random.Random(7)
        sent = []
        for i in range(300):
            ext, rtr = i % 3 == 1, i % 7 == 3
            ident = rnd.getrandbits(29) if ext else rnd.getrandbits(11)
            dlc = i % 9
            sent.append((ident, ext, rtr, dlc, b"" if rtr else bytes(rnd.getrandbits(8) for _ in range(dlc))))
        answers = slcan("".join(slcan_line(f) + "\r" for f in sent), secs=3.0)
        v.pump(2.0, lambda: len(v.frames) >= 600)
        a1 = app()
        lines = [x for x in answers.split(b"\r") if x and x[:1] in b"tTrR"]
        acks = answers.count(b"z\r") + answers.count(b"Z\r")
        rx_slcan = [x.decode() for x in lines]
        rep.check("loopback, 300 frames from slcan (std, ext, RTR, DLC 0-8): slcan gets each back once, "
                  "never a TX echo", acks == 300 and rx_slcan == [slcan_line(f) for f in sent],
                  f"{acks} acks, {len(rx_slcan)} frames back")
        tx = [f for f in v.frames if f[4]]
        rx = [f for f in v.frames if not f[4]]
        key = lambda f: (f[1], f[2], f[3], f[5], f[6])         # noqa: E731
        want = [(i, e, r, d, b"" if r else x) for i, e, r, d, x in sent]
        rep.check("the view gets each frame twice: the TX echo (bit 31) and the looped RX, each in order",
                  [key(f) for f in tx] == want and [key(f) for f in rx] == want and v.bad == 0,
                  f"{len(tx)} TX, {len(rx)} RX, {v.bad} bad batches")
        mono = all(b[0] >= a[0] for a, b in zip(v.frames, v.frames[1:]))
        rep.check("view times never go back; no batch flagged with losses", mono and v.flags == 0, f"flags {v.flags}")
        rep.check("tx = confirmed sent, tx_loaded = loaded: both +300; view_frames +600, view_drops and echo_drops +0",
                  a1["tx"] - a0["tx"] == 300 and a1["tx_loaded"] - a0["tx_loaded"] == 300
                  and a1["view_frames"] - a0["view_frames"] == 600 and a1["view_drops"] == a0["view_drops"]
                  and a1["echo_drops"] == a0["echo_drops"],
                  f"tx +{a1['tx'] - a0['tx']}, tx_loaded +{a1['tx_loaded'] - a0['tx_loaded']}, "
                  f"view_frames +{a1['view_frames'] - a0['view_frames']}, "
                  f"drops +{a1['view_drops'] - a0['view_drops']}/+{a1['echo_drops'] - a0['echo_drops']}")

        # ownership: slcan wins
        slcan("C\r")
        rep.check("slcan C closes a bus the page opened", app()["bus"] == "closed", app()["bus"])
        act("can.bus", "mode=listen&bitrate=500000")
        o0 = app()["opens"]
        r = slcan("S6\rO\r", want=2)
        a2 = app()
        rep.check("page has the bus (listen-only); slcan S6 + O: answered, the bus reopened in normal mode by slcan",
                  r == b"\r\r" and a2["bus"] == "normal" and a2["opened_by"] == "slcan" and a2["opens"] == o0 + 1
                  and a2["last_close"] == "taken over by slcan", f"{r!r} {a2['bus']} by {a2['opened_by']}, "
                  f"last_close {a2['last_close']!r}")
        s, j = act("can.bus", "mode=closed")
        rep.check("the page cannot close a bus slcan opened: 409, and the answer names the way out (turn slcan off)",
                  s == 409 and "turn slcan off" in j.get("why", "") and app()["bus"] == "normal", f"{s} {j.get('why')!r}")
        r = slcan("S8\r", want=1)
        rep.check("slcan S while slcan has the bus open: BEL", r == b"\a", repr(r))
        slcan("C\r")
        act("can.bus", "mode=normal&bitrate=500000")
        o1 = app()["opens"]
        r = slcan("S6\rO\r", want=2)
        a3 = app()
        rep.check("page has the bus in normal mode at 500k; slcan S6 + O: handed over without reopening",
                  r == b"\r\r" and a3["opened_by"] == "slcan" and a3["opens"] == o1 and a3["bus"] == "normal",
                  f"{r!r} opens +{a3['opens'] - o1}, by {a3['opened_by']}")
        slcan("C\r")
        act("can.bus", "mode=listen&bitrate=500000")
        a5 = app()
        r = slcan("t1232AABB\r", want=1)
        v.frames = []
        v.pump(1.0)
        a6 = app()
        rep.check("listen-only never transmits: slcan's frame refused (BEL), no TX in the view, tx unchanged",
                  r == b"\a" and not [f for f in v.frames if f[4]] and a6["tx_loaded"] == a5["tx_loaded"], repr(r))
        # a slow bus: the TX queue fills and stays full for long, yet frames
        # keep leaving: input waits, nothing is refused (BEL would be lost)
        slcan("C\r")
        act("can.bus", "mode=loopback&bitrate=20000")
        slow = [(0x123, False, False, 8, struct.pack(">Q", i)) for i in range(400)]
        sl.sendall("".join(slcan_line(f) + "\r" for f in slow).encode())
        got, t_end = b"", time.monotonic() + 15
        while time.monotonic() < t_end and got.count(b"\r") < 800 and b"\a" not in got:
            try:
                got += sl.recv(65536)
            except socket.timeout:
                pass
        back = [x.decode() for x in got.replace(b"\a", b"").split(b"\r") if x[:1] == b"t"]
        rep.check("loopback at 20 kbit/s, 400 frames from slcan at once (the queue full for seconds): "
                  "400 acks, no BEL, all back in order", got.count(b"z\r") == 400 and b"\a" not in got
                  and back == [slcan_line(f) for f in slow],
                  f"{got.count(b'z' + bytes([13]))} acks, {got.count(bytes([7]))} BEL, {len(back)} back")
        v.pump(3.0, lambda: len(v.frames) >= 800)

        # a page that stops reading: its view loses frames, slcan waits for nothing
        slcan("C\r")
        act("can.bus", "mode=loopback&bitrate=500000")
        vs = CanView(ip, token, rcvbuf=2048)              # takes the stream over; never read
        ws0, d0 = get_info(ip)["ws"], app()["view_drops"]
        ended = lambda w: w["stalls"] + w["dead"] > ws0["stalls"] + ws0["dead"]   # noqa: E731
        t_stall = time.monotonic()
        burst = [(0x321, False, False, 8, struct.pack(">Q", i)) for i in range(300)]
        for _ in range(10):
            slcan("".join(slcan_line(f) + "\r" for f in burst), secs=1.0)
            if app()["view_drops"] > d0:
                break
        d1 = app()["view_drops"]
        lat, buf = [], b""
        for i in range(100):                                # 20 frames/s
            line = slcan_line((0x456, False, False, 8, struct.pack(">Q", i)))
            t0 = time.monotonic()
            sl.sendall((line + "\r").encode())
            while (line.encode() + b"\r") not in buf and time.monotonic() - t0 < 2:
                try:
                    buf += sl.recv(65536)
                except socket.timeout:
                    pass
            lat.append(time.monotonic() - t0)
            buf = buf[buf.find(line.encode() + b"\r") + len(line) + 1:] if (line.encode() + b"\r") in buf else b""
            time.sleep(max(0.0, 0.05 - (time.monotonic() - t0)))
        d2 = app()["view_drops"]
        rep.check("a view client that stops reading: the view counts its losses, slcan's frames come back "
                  "within 30 ms each (100 at 20 frames/s)", d1 > d0 and d2 >= d1 + 100 and max(lat) < 0.03,
                  f"view_drops +{d1 - d0} in the burst, +{d2 - d1} slow; slcan latency max {max(lat) * 1000:.1f} ms")
        # a reader that stopped closes its window: lwIP keeps the data unsent
        # (not unacknowledged), so the silence rule (30 s, ws.dead) ends it
        # rather than the stall rule (ws.stalls, unacknowledged data)
        while time.monotonic() - t_stall < 40 and not ended(get_info(ip)["ws"]):
            time.sleep(0.5)
        w1 = get_info(ip)["ws"]
        rep.check("the stream of the page that stopped reading is ended (silence or stall rule); the view is off",
                  ended(w1) and app()["view_subscribed"] is False,
                  f"after {time.monotonic() - t_stall:.0f} s: dead +{w1['dead'] - ws0['dead']}, "
                  f"stalls +{w1['stalls'] - ws0['stalls']}, last_close {w1.get('last_close')!r}")
        vs.ws.close()
        v.ws.close()
        v = CanView(ip, token)
        slcan("C\r", want=1)

        slcan("S6\rO\r", want=2)                     # slcan's bus again, for the off switch
        act("can.slcan", "on=0")
        time.sleep(0.3)
        a4 = app()
        rep.check("turning slcan off from the page ends the client and closes the bus slcan opened",
                  a4["bus"] == "closed" and not a4["slcan_connected"], f"{a4['bus']} {a4['last_close']!r}")
        sl.close()
        sl = None
        v.ws.control({"unsub": "can.frames"})
        time.sleep(0.3)
        rep.check("unsubscribed: the view and the TX echo stop", app()["view_subscribed"] is False)
        v.ws.close()
    except Exception as e:                                      # noqa: BLE001
        rep.check("can view and ownership checks ran", False, repr(e))
    finally:
        if sl:
            try:
                sl.sendall(b"C\r")
            except OSError:
                pass
            sl.close()
        act("can.bus", "mode=closed")
        act("can.slcan", "on=0")


def wait_job(ip, job, timeout=30.0):
    t0 = time.time()
    while time.time() - t0 < timeout:
        s, _, b = req(ip, "GET", "/api/job")
        j = json.loads(b) if s == 200 else {}
        if j.get("job") == job and j.get("state") == "done":
            return j
        time.sleep(0.05)
    return j


def test_actions(rep, ip, token):
    """App API (phase 2): action list, one job at a time, data source."""
    rep.section("app API: actions and jobs")
    T = {TOKEN_HEADER: token}
    s, _, b = req(ip, "GET", "/api/session")
    sess = json.loads(b)
    info = get_info(ip)
    rep.check("API version 1 in /api/session and /api/info, app probe",
              sess.get("api") == 1 and info.get("api") == 1 and sess.get("app") == "probe"
              and info.get("app", {}).get("name") == "probe", f"session {sess.get('api')} info {info.get('api')}")
    rep.check("net_state leased", info.get("net_state") == "leased", str(info.get("net_state")))
    s, _, b = req(ip, "GET", "/api/actions")
    acts = {a["id"]: a for a in json.loads(b).get("actions", [])} if s == 200 else {}
    rep.check("GET /api/actions lists probe.consume (needs_source) and probe.wait",
              acts.get("probe.consume", {}).get("flags") == ["needs_source"]
              and acts.get("probe.wait", {}).get("flags") == [], ", ".join(acts))
    s, _, _ = req(ip, "POST", "/api/action/probe.wait?ms=100")
    rep.check("start without token -> 403", s == 403, str(s))
    s, _, b = req(ip, "POST", "/api/action/nope", headers=T)
    rep.check("unknown action -> 404", s == 404, str(s))
    s, _, b = req(ip, "POST", "/api/action/probe.wait", headers=T)
    rep.check("missing parameter -> 400", s == 400, str(s))
    s, _, b = req(ip, "POST", "/api/action/probe.wait?ms=0000000000000000005", headers=T)
    rep.check("parameter too long for the app's buffer -> 400 (not truncated to ms=0)", s == 400, f"{s} {b[:60]!r}")
    s, _, b = req(ip, "GET", "/api/source?kb=000000000000000000001")
    rep.check("GET /api/source with kb too long -> 400", s == 400, f"{s} {b[:60]!r}")

    # long job: busy, progress, cancel
    s, _, b = req(ip, "POST", "/api/action/probe.wait?ms=5000", headers=T)
    r = json.loads(b) if s == 200 else {}
    job = r.get("job")
    rep.check("start probe.wait ms=5000 -> 200 running", s == 200 and r.get("state") == "running", f"{s} {b[:80]!r}")
    time.sleep(0.6)
    s, h, b = req(ip, "POST", "/api/action/probe.wait?ms=10", headers=T)
    busy = json.loads(b) if b.startswith(b"{") else {}
    rep.check("second start while running -> 409 with the running job",
              s == 409 and busy.get("job") == job and busy.get("action") == "probe.wait", f"{s} {b[:80]!r}")
    rep.check("409 refusal says Connection: close (the body is not read)",
              h.get("connection", "").lower() == "close", h.get("connection", "missing"))
    s, _, b = req(ip, "GET", "/api/job")
    j = json.loads(b)
    rep.check("GET /api/job: running, progress 5..95 %", j.get("job") == job and j.get("state") == "running"
              and 5 <= j.get("percent", -1) <= 95, f"{j.get('state')} {j.get('percent')} %")
    t0 = time.perf_counter()
    for _ in range(50):
        req(ip, "GET", "/api/job")
    rate = 50 / (time.perf_counter() - t0)
    rep.check("GET /api/job is cheap (>= 20 polls/s)", rate >= 20, f"{rate:.0f}/s")
    s, _, b = req(ip, "POST", "/api/job/cancel", headers=T)
    j = wait_job(ip, job, 2)
    rep.check("cancel -> job done, failed, 'cancelled'",
              s == 200 and j.get("pass") is False and j.get("message") == "cancelled", f"{s} {j}")
    # short job with parameters in the body; the result survives until the next job
    s, _, b = req(ip, "POST", "/api/action/probe.wait", headers=dict(T, **{
        "Content-Type": "application/x-www-form-urlencoded"}), body=b"ms=300")
    job = json.loads(b).get("job") if s == 200 else None
    j = wait_job(ip, job, 5)
    rep.check("params in body: probe.wait ms=300 -> PASS 'waited 300 ms'",
              j.get("pass") is True and j.get("message") == "waited 300 ms", str(j))
    time.sleep(0.3)
    s, _, b = req(ip, "GET", "/api/job")
    rep.check("result still there on a later GET /api/job", json.loads(b) == j)
    s, _, _ = req(ip, "POST", "/api/action/probe.wait", headers=T)
    s2, _, b = req(ip, "GET", "/api/job")
    rep.check("a refused start (400) keeps the last result", s == 400 and json.loads(b) == j, f"{s}")

    # data source: upload through probe.consume
    body = os.urandom(2 * 1024 * 1024)
    crc = zlib.crc32(body)
    t0 = time.perf_counter()
    s, _, b = req(ip, "POST", "/api/action/probe.consume?work=0", headers=T, body=body, timeout=60)
    job = json.loads(b).get("job") if s == 200 else None
    j = wait_job(ip, job, 10)
    dt = time.perf_counter() - t0
    rep.check("probe.consume 2 MB: PASS, CRC matches, bytes = size",
              j.get("pass") is True and f"crc32 {crc:08x}" in j.get("message", "")
              and j.get("bytes") == j.get("size") == len(body), j.get("message", str(j)))
    rep.check("data-source upload >= 300000 B/s (work=0)", len(body) / dt >= 300000, f"{len(body) / dt:.0f} B/s")
    body = os.urandom(512 * 1024)
    t0 = time.perf_counter()
    s, _, b = req(ip, "POST", "/api/action/probe.consume?work=4000", headers=T, body=body, timeout=60)
    j = wait_job(ip, json.loads(b).get("job") if s == 200 else None, 10)
    dt = time.perf_counter() - t0
    # A pacing sanity check, not a precision one: 4000 us/KB alone would be
    # 250 KB/s, and the request, job start and polling shift it a little.
    # Observed on one board, same firmware: 229 and 235 KB/s; 230-270 failed
    # the first by 1 KB/s.
    rep.check("work=4000 us/KB paces the upload through the TCP window (220-280 KB/s)",
              j.get("pass") is True and 220 * 1024 <= len(body) / dt <= 280 * 1024,
              f"{len(body) / dt / 1024:.0f} KB/s")
    # upload aborted halfway: the job fails, the next one can start
    sk = socket.create_connection((ip, 80), timeout=5)
    sk.sendall(f"POST /api/action/probe.consume HTTP/1.1\r\nHost: {ip}\r\n{TOKEN_HEADER}: {token}\r\n"
               f"Content-Length: 1048576\r\n\r\n".encode() + bytes(200000))
    time.sleep(0.5)
    s, _, b = req(ip, "GET", "/api/job")
    job = json.loads(b).get("job")
    sk.close()
    j = wait_job(ip, job, 5)
    rep.check("upload aborted -> job failed 'upload aborted'",
              j.get("pass") is False and j.get("message") == "upload aborted", str(j))
    s, _, b = req(ip, "POST", "/api/action/probe.wait?ms=0", headers=T)
    rep.check("next job starts after the abort", s == 200 and json.loads(b).get("state") == "done", f"{s} {b[:60]!r}")


ECHO_PORT = 7


def tcp_svc(ip, name):
    return next((t for t in get_info(ip).get("tcp", []) if t["name"] == name), None)


def echo_set(ip, token, on):
    s, _, b = req(ip, "POST", f"/api/action/probe.echo?on={1 if on else 0}", headers={TOKEN_HEADER: token})
    return s, b


def tcp_connect(ip, port, rcvbuf=None, sndbuf=None):
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    if rcvbuf:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, rcvbuf)
    if sndbuf:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, sndbuf)
    s.settimeout(3)
    s.connect((ip, port))
    return s


def tcp_read_until_closed(s, limit=2.0):
    """bytes read until the peer closes or resets ("" and True), or until
    limit s pass (data and False)"""
    s.settimeout(limit)
    got = b""
    try:
        while True:
            b = s.recv(4096)
            if not b:
                return got, True
            got += b
    except (ConnectionResetError, BrokenPipeError):
        return got, True
    except socket.timeout:
        return got, False


def test_tcp_service(rep, ip, token):
    """Raw TCP service (usbnic/tcp.h) through probe's echo service on port 7:
    off after boot, on/off by action, one connection, HTTP-looking
    connections closed before the app sees a byte, backpressure, close
    when turned off. (The leasing-host rule needs a second host on the
    link: not tested here.)"""
    rep.section("raw TCP service (probe echo, port 7)")
    t0 = tcp_svc(ip, "echo")
    if t0 is None:
        print("  SKIP  no echo service in /api/info (older firmware)")
        return
    echo_set(ip, token, False)
    try:
        tcp_connect(ip, ECHO_PORT).close()
        refused = False
    except (ConnectionRefusedError, ConnectionResetError):
        refused = True
    except OSError as e:
        refused = f"other: {e}"
    rep.check("off (the state after boot): a connection is refused", refused is True, str(refused))
    s, b = echo_set(ip, token, True)
    t1 = tcp_svc(ip, "echo")
    rep.check("POST /api/action/probe.echo?on=1 turns it on (/api/info tcp[].on)", s == 200 and t1["on"], f"{s} {b[:80]!r}")
    s, _, _ = req(ip, "POST", "/api/action/probe.echo?on=1")
    rep.check("turning it on without the token -> 403", s == 403, str(s))

    try:
        c = tcp_connect(ip, ECHO_PORT)
        c.sendall(b"hello raw tcp\n")
        c.settimeout(2)
        got = b""
        while len(got) < 14:
            got += c.recv(64)
        rep.check("echo: what is sent comes back", got == b"hello raw tcp\n", repr(got))
        before = tcp_svc(ip, "echo")
        c2 = tcp_connect(ip, ECHO_PORT)
        c2.sendall(b"second\n")
        data2, closed2 = tcp_read_until_closed(c2)
        c2.close()
        after = tcp_svc(ip, "echo")
        rep.check("a second connection while one is open: reset, nothing echoed",
                  closed2 and not data2 and after["refused_busy"] == before["refused_busy"] + 1,
                  f"closed {closed2}, got {data2!r}, refused_busy +{after['refused_busy'] - before['refused_busy']}")
        c.sendall(b"still here\n")
        got = c.recv(64)
        rep.check("the first connection keeps working", got == b"still here\n", repr(got))
        c.close()
    except OSError as e:
        rep.check("echo connection", False, str(e))

    for label, parts in (("a browser-style POST", [b"POST /x HTTP/1.1\r\nHost: a\r\nContent-Length: 10\r\n\r\nt1232AABB\r"]),
                         ("GET in one piece", [b"GET / HTTP/1.1\r\n\r\n"]),
                         ("POST split after two bytes", [b"PO", b"ST / HTTP/1.1\r\n\r\nC\r"]),
                         ("lower-case options", [b"options * HTTP/1.1\r\n\r\n"])):
        before, info0 = tcp_svc(ip, "echo"), get_info(ip)
        try:
            c = tcp_connect(ip, ECHO_PORT)
            for p in parts:
                c.sendall(p)
                time.sleep(0.3)
            data, closed = tcp_read_until_closed(c)
            c.close()
        except OSError as e:
            data, closed = b"", f"error {e}"
        after, info1 = tcp_svc(ip, "echo"), get_info(ip)
        rep.check(f"{label}: closed before the app sees a byte (nothing echoed, app byte count unchanged)",
                  closed is True and not data and after["http_rejected"] == before["http_rejected"] + 1
                  and after["accepted"] == before["accepted"]
                  and info1["app"]["echo_bytes"] == info0["app"]["echo_bytes"],
                  f"closed {closed}, got {data!r}, http_rejected +{after['http_rejected'] - before['http_rejected']}")

    try:
        c = tcp_connect(ip, ECHO_PORT)
        c.sendall(b"PING\n")
        c.settimeout(2)
        got = c.recv(64)
        c.close()
        rep.check("a line that only starts like a method (PING) is passed on", got == b"PING\n", repr(got))
    except OSError as e:
        rep.check("PING echoed", False, str(e))

    # slcan's single-letter commands that also start a method name (O: OPTIONS,
    # C: CONNECT, P: POST/PUT/PATCH/PRI), in one segment and split before the CR
    for cmd in (b"O\r", b"C\r", b"P\r", b"L\r"):
        for split in (False, True):
            try:
                c = tcp_connect(ip, ECHO_PORT)
                c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                if split:
                    c.sendall(cmd[:1])
                    time.sleep(0.3)
                    c.sendall(cmd[1:])
                else:
                    c.sendall(cmd)
                c.settimeout(2)
                got = b""
                while len(got) < len(cmd):
                    b = c.recv(64)
                    if not b:
                        break
                    got += b
                c.close()
            except OSError as e:
                got = f"error {e}".encode()
            rep.check(f"{cmd!r} {'split before the CR' if split else 'in one segment'} is passed on",
                      got == cmd, repr(got))

    try:
        c = tcp_connect(ip, ECHO_PORT)
        time.sleep(3)                       # python-can waits 2 s after connecting
        c.sendall(b"C\r")
        c.settimeout(2)
        got = c.recv(64)
        c.close()
        rep.check("a connection silent for 3 s, then a command, is passed on (python-can's start)",
                  got == b"C\r", repr(got))
    except OSError as e:
        rep.check("silent connection", False, str(e))

    # a connection that never sent a byte gives way to a new one
    before = tcp_svc(ip, "echo")
    try:
        c1 = tcp_connect(ip, ECHO_PORT)
        time.sleep(0.3)
        c2 = tcp_connect(ip, ECHO_PORT)
        c2.sendall(b"new one\n")
        c2.settimeout(2)
        got = c2.recv(64)
        data1, closed1 = tcp_read_until_closed(c1)
        c1.close()
        c2.close()
        after = tcp_svc(ip, "echo")
        rep.check("a silent connection gives way to a new one (the new one works, the silent one is reset)",
                  got == b"new one\n" and closed1 is True and not data1
                  and after["replaced"] == before["replaced"] + 1
                  and after["refused_busy"] == before["refused_busy"],
                  f"new got {got!r}, silent closed {closed1}, replaced +{after['replaced'] - before['replaced']}")
    except OSError as e:
        rep.check("silent connection replaced", False, str(e))

    # a connection that never sends a byte is closed after 30 s
    before = tcp_svc(ip, "echo")
    try:
        c = tcp_connect(ip, ECHO_PORT)
        t0 = time.monotonic()
        data, closed = tcp_read_until_closed(c, 40.0)
        dt = time.monotonic() - t0
        c.close()
        after = tcp_svc(ip, "echo")
        rep.check("a connection that sends nothing is closed after 30 s",
                  closed is True and not data and 29.0 <= dt <= 32.0 and after["silent"] == before["silent"] + 1,
                  f"closed {closed} after {dt:.1f} s, silent +{after['silent'] - before['silent']}")
    except OSError as e:
        rep.check("silent connection closed", False, str(e))

    before = tcp_svc(ip, "echo")
    try:
        c = tcp_connect(ip, ECHO_PORT)
        c.sendall(b"P")
        data, closed = tcp_read_until_closed(c, 4.0)
        c.close()
    except OSError as e:
        data, closed = b"", f"error {e}"
    after = tcp_svc(ip, "echo")
    rep.check("a connection still ambiguous ~2 s after its first byte (\"P\") is closed, nothing passed on",
              closed is True and not data and after["undecided"] == before["undecided"] + 1, f"closed {closed}")

    # backpressure: small buffers on this side; a writer that does not read stalls
    try:
        c = tcp_connect(ip, ECHO_PORT, rcvbuf=4096, sndbuf=4096)
        c.setblocking(False)
        blob = pattern(1024 * 1024)
        sent, t_last = 0, time.time()
        while time.time() - t_last < 1.0 and sent < len(blob):
            try:
                n = c.send(blob[sent:sent + 4096])
                sent += n
                t_last = time.time()
            except BlockingIOError:
                time.sleep(0.01)
        stalled_at = sent
        rep.check("a client that writes without reading stalls (the device holds its window closed)",
                  stalled_at < 256 * 1024, f"stalled after {stalled_at} bytes")
        got = bytearray()
        t0 = time.time()
        while len(got) < len(blob) and time.time() - t0 < 30:
            if sent < len(blob):
                try:
                    sent += c.send(blob[sent:sent + 4096])
                except BlockingIOError:
                    pass
            try:
                b = c.recv(65536)
                if not b:
                    break
                got += b
            except BlockingIOError:
                time.sleep(0.001)
        dt = time.time() - t0
        c.close()
        rep.check("then reading: 1 MB echoed complete and in order",
                  bytes(got) == blob, f"{len(got)} of {len(blob)} bytes in {dt:.1f} s "
                  f"({len(got) / dt / 1024:.0f} KB/s each way)")
    except OSError as e:
        rep.check("backpressure run", False, str(e))

    try:
        c = tcp_connect(ip, ECHO_PORT)
        c.sendall(b"x")
        c.recv(8)
        s, b = echo_set(ip, token, False)
        data, closed = tcp_read_until_closed(c)
        c.close()
        try:
            tcp_connect(ip, ECHO_PORT).close()
            refused = False
        except (ConnectionRefusedError, ConnectionResetError):
            refused = True
        rep.check("turned off: the open connection is closed, new ones refused",
                  s == 200 and closed is True and refused is True and not tcp_svc(ip, "echo")["on"],
                  f"{s}, closed {closed}, refused {refused}")
    except OSError as e:
        rep.check("turn off", False, str(e))
    finally:
        echo_set(ip, token, False)


def test_http_stall(rep, ip, token):
    """A client that stops mid-POST or never reads its response must not keep
    a connection slot (or the one-upload lock) forever."""
    rep.section("HTTP server: stalled connections are closed (~25 s)")
    before = get_info(ip)
    # 1. POST that sends half its body, then nothing
    post = socket.create_connection((ip, 80), timeout=5)
    post.sendall(f"POST /api/sink?work=0 HTTP/1.1\r\nHost: {ip}\r\n{TOKEN_HEADER}: {token}\r\n"
                 f"Content-Length: 1048576\r\n\r\n".encode() + bytes(65536))
    # 2. GET whose response is never read (window closes)
    get = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    get.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
    get.settimeout(5)
    get.connect((ip, 80))
    get.sendall(f"GET /api/source?kb=4096 HTTP/1.1\r\nHost: {ip}\r\n\r\n".encode())
    time.sleep(1)
    s, _, _ = req(ip, "POST", "/api/sink?work=0", headers={TOKEN_HEADER: token}, body=b"x" * 10)
    rep.check("second upload while the first is stuck -> 503", s == 503, str(s))
    mid = get_info(ip)                  # http_conns includes this request
    time.sleep(25)
    after = get_info(ip)
    rep.check("both stalled connections closed by the device",
              after["http_stalled"] - before["http_stalled"] == 2 and after["http_conns"] <= 1,
              f"stalled +{after['http_stalled'] - before['http_stalled']}, conns {mid['http_conns']} -> {after['http_conns']}")
    rep.check("stuck upload counted as aborted", app_n(after, "sink_aborts") - app_n(before, "sink_aborts") == 1,
              f"sink_aborts +{app_n(after, 'sink_aborts') - app_n(before, 'sink_aborts')}")
    s, _, b = req(ip, "POST", "/api/sink?work=0", headers={TOKEN_HEADER: token}, body=b"x" * 10)
    rep.check("upload lock released: next upload -> 200", s == 200, f"{s} {b[:60]!r}")
    post.close()
    get.close()


# ---------------------------------------------------------------- CSRF

def test_csrf(rep, ip, info, token):
    rep.section("CSRF matrix (POST /api/csrf-check)")
    host = info["hostname"]
    hdr = TOKEN_HEADER
    cases = [
        ("token, Host=ip", {hdr: token}, 200),
        ("token, Host=ip:80", {hdr: token, "Host": ip + ":80"}, 200),
        ("token, Host=<host>.local", {hdr: token, "Host": host + ".local"}, 200),
        ("token, Host=<HOST>.USB", {hdr: token, "Host": host.upper() + ".USB"}, 200),
        (f"token, Host={ALIAS}, Origin=http://{ALIAS}", {hdr: token, "Host": ALIAS, "Origin": "http://" + ALIAS}, 200),
        ("token, Origin=http://<ip>", {hdr: token, "Origin": "http://" + ip}, 200),
        ("no token", {}, 403),
        ("wrong token", {hdr: "0" * 32}, 403),
        ("token prefix only", {hdr: token[:16]}, 403),
        ("token, Host=evil.example", {hdr: token, "Host": "evil.example"}, 403),
        ("token, Host=<ip>.evil.example", {hdr: token, "Host": ip + ".evil.example"}, 403),
        ("token, no Host", {hdr: token, "Host": None}, 403),
        ("token, Origin=http://evil.example", {hdr: token, "Origin": "http://evil.example"}, 403),
        ("token, Origin=https://<ip>", {hdr: token, "Origin": "https://" + ip}, 403),
        ("token, Origin=null", {hdr: token, "Origin": "null"}, 403),
    ]
    before = get_info(ip)["csrf_reject"]
    rejects = 0
    for name, h, want in cases:
        s, hh, _ = req(ip, "POST", "/api/csrf-check", headers=h, body=b"x")
        acao = [k for k in hh if k.startswith("access-control-")]
        rep.check(f"{name} -> {want}", s == want and not acao, f"got {s}" + (f", CORS headers {acao}" if acao else ""))
        rejects += want == 403
    after = get_info(ip)["csrf_reject"]
    rep.check("device counted every reject", after - before == rejects, f"{after - before} of {rejects}")
    # the own server answers OPTIONS with 405 (phase 1 httpd: 501 or close); either way
    # the browser's preflight fails, which is what matters.
    try:
        s, hh, _ = req(ip, "OPTIONS", "/api/csrf-check",
                       headers={"Origin": "http://evil.example", "Access-Control-Request-Method": "POST",
                                "Access-Control-Request-Headers": hdr.lower()})
    except (http.client.HTTPException, ConnectionError) as e:
        s, hh = f"closed ({type(e).__name__})", {}
    rep.check("OPTIONS preflight -> refused, no CORS headers",
              (not isinstance(s, int) or s >= 400) and not [k for k in hh if k.startswith("access-control-")], str(s))
    s, _, _ = req(ip, "POST", "/api/bootsel", headers={"Origin": "http://evil.example", hdr: token}, body=b"x")
    rep.check("bootsel with foreign Origin -> 403 (device keeps running)", s == 403, str(s))
    time.sleep(0.5)
    rep.check("device still up", get_info(ip)["uptime_s"] >= 0)


# ---------------------------------------------------------------- throughput

def mix32(x):
    x ^= x >> 16
    x = (x * 0x7feb352d) & 0xFFFFFFFF
    x ^= x >> 15
    x = (x * 0x846ca68b) & 0xFFFFFFFF
    x ^= x >> 16
    return x


def pattern(n):
    words = (n + 3) // 4
    return struct.pack(f"<{words}I", *(mix32(w) for w in range(words)))[:n]


def download(ip, kb):
    c = http.client.HTTPConnection(ip, 80, timeout=30)
    t0 = time.perf_counter()
    c.request("GET", f"/api/source?kb={kb}", headers={"Host": ip})
    r = c.getresponse()
    t_hdr = time.perf_counter()
    chunks, first = [], None
    while True:
        b = r.read(65536)
        if not b:
            break
        if first is None:
            first = time.perf_counter()
        chunks.append(b)
    t1 = time.perf_counter()
    c.close()
    data = b"".join(chunks)
    return r.status, data, len(data) / (t1 - t0), (t_hdr - t0) * 1000


def upload(ip, body, work, token):
    t0 = time.perf_counter()
    s, _, b = req(ip, "POST", f"/api/sink?work={work}", headers={TOKEN_HEADER: token},
                  body=body, timeout=60)
    t1 = time.perf_counter()
    return s, json.loads(b) if s == 200 else None, len(body) / (t1 - t0)


def test_throughput(rep, ip, kb, runs, min_down, min_up, token):
    rep.section(f"throughput (median of {runs} x {kb} KB)")
    n = kb * 1024
    exp_crc = zlib.crc32(pattern(n))
    speeds, crc_ok = [], True
    for i in range(runs):
        s, data, bps, ttfb = download(ip, kb)
        ok = s == 200 and len(data) == n and zlib.crc32(data) == exp_crc
        crc_ok &= ok
        speeds.append(bps)
        print(f"        download {i + 1}: {bps:9.0f} B/s  ttfb {ttfb:5.1f} ms  crc {'ok' if ok else 'BAD'}")
    med_down = statistics.median(speeds)
    rep.check("download: status, length and CRC32", crc_ok, f"crc32 {exp_crc:08x}")
    rep.check(f"download median >= {min_down} B/s", med_down >= min_down,
              f"median {med_down:.0f} B/s, min {min(speeds):.0f}, max {max(speeds):.0f}")
    body = os.urandom(n)
    up = {}
    for work in (0, 2000):
        speeds, all_seen = [], True
        for i in range(runs):
            s, res, bps = upload(ip, body, work, token)
            seen = s == 200 and res and res["bytes"] == n
            all_seen &= bool(seen)
            speeds.append(bps)
            print(f"        upload work={work} {i + 1}: {bps:9.0f} B/s  device {res['kBps'] if res else '-'} KB/s")
        up[work] = statistics.median(speeds)
        rep.check(f"upload work={work}: device saw every byte", all_seen)
    rep.check(f"upload (work=0) median >= {min_up} B/s", up[0] >= min_up, f"median {up[0]:.0f} B/s")
    print(f"        upload work=2000 median {up[2000]:.0f} B/s (paced by the device, informational)")
    return {"download_median_Bps": round(med_down), "upload_median_Bps": round(up[0]),
            "upload_work2000_median_Bps": round(up[2000])}


# ---------------------------------------------------------------- WebSocket stream

def ws_ch(hello, name):
    """channel number of name from the hello message, or None"""
    ch = hello.get("channels", [])
    return ch.index(name) + 1 if name in ch else None


def ws_alive(ws, payload=b"alive?"):
    """the stream answers a ping with the same payload"""
    try:
        ws.send_frame(wsclient.OP_PING, payload)
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline:
            _, op, p, _ = ws.recv_frame(deadline - time.monotonic())
            if op == wsclient.OP_PONG:
                return p == payload
            if op == wsclient.OP_CLOSE:
                return False
    except (OSError, wsclient.WsClosed):
        return False
    return False


def ws_close_code(ws, timeout=3.0):
    """read until the device closes: its close code (None: no close frame),
    and whether the TCP connection then ended too"""
    code = "none"
    try:
        while True:
            ws.recv(timeout)
    except wsclient.WsClosed as e:
        code = e.code
    except (socket.timeout, OSError):
        return "timeout", False
    ended = False
    try:
        while True:
            ws.recv_frame(timeout)
    except wsclient.WsClosed:
        ended = True
    except ConnectionResetError:
        ended = True
    except (socket.timeout, OSError):
        ended = False
    ws.sock.close()
    return code, ended


def ws_quiet_for(ws, ch, secs):
    """messages on channel ch within secs"""
    n = 0
    deadline = time.monotonic() + secs
    while True:
        left = deadline - time.monotonic()
        if left <= 0:
            return n
        try:
            c, _, _ = ws.recv(left)
            n += c == ch
        except socket.timeout:
            return n


def test_ws(rep, ip, info, token, app, min_ws, kb, runs):
    """The WebSocket stream (usbnic/ws.h): the handshake checks, takeover,
    the protocol rules, the log channel, and on probe the throughput
    channel, HTTP alongside, and an unplug (usb-reconnect). Returns the
    tx_drops the re-enumeration caused (expected, not a failure)."""
    rep.section("WebSocket stream (/api/ws)")
    if "ws" not in info:
        print("  SKIP  no WebSocket stream in /api/info (older firmware)")
        return 0
    ws_info = lambda: get_info(ip)["ws"]                     # noqa: E731
    s0 = ws_info()

    # ---- the handshake
    try:
        a = wsclient.WsClient(ip, token)
        hello = a.recv_control()
        rep.check("valid handshake: 101, accept key, protocol usbnic.1 (not the token)",
                  a.protocol == "usbnic.1" and token not in json.dumps(a.headers), f"protocol {a.protocol}")
    except Exception as e:                                      # noqa: BLE001
        rep.check("valid handshake: 101", False, repr(e))
        return 0
    rep.check("hello on the control channel: api, channels incl. log",
              hello.get("hello") == 1 and hello.get("api") == info.get("api") and "log" in hello.get("channels", []),
              json.dumps(hello))
    host = info["hostname"]
    bad_tok = "0" * len(token) if token != "0" * len(token) else "1" * len(token)
    cases = [
        ("no Origin", dict(origin=False), 403, "no origin"),
        ("Origin http://evil.example", dict(origin="http://evil.example"), 403, "bad origin"),
        ("Origin null", dict(origin="null"), 403, "bad origin"),
        ("Origin with a port", dict(origin=f"http://{ip}:80"), 403, "bad origin"),
        ("Origin https://", dict(origin=f"https://{ip}"), 403, "bad origin"),
        ("Origin of another device-like name", dict(origin=f"http://{host}.local.evil.example"), 403, "bad origin"),
        ("Host evil.example (DNS rebinding)", dict(host="evil.example", origin="http://evil.example"), 403, "bad host"),
        ("no subprotocol header", dict(protocols=False), 403, "no protocol"),
        ("the token without usbnic.1", dict(protocols=f"t.{token}"), 403, "no protocol"),
        ("usbnic.1 without the token", dict(protocols="usbnic.1"), 403, "no token"),
        ("a wrong token", dict(protocols=f"usbnic.1, t.{bad_tok}"), 403, "bad token"),
        ("the token one character short", dict(protocols=f"usbnic.1, t.{token[:-1]}"), 403, "bad token"),
        ("version 8", dict(version="8"), 426, "version"),
        ("no version", dict(version=False), 426, "version"),
        ("a bad key", dict(key="c2hvcnQ="), 400, "bad key"),
        ("not an upgrade (no Upgrade header)",
         dict(request=f"GET /api/ws HTTP/1.1\r\nHost: {ip}\r\nOrigin: http://{ip}\r\nConnection: Upgrade\r\n"
                      f"Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                      f"Sec-WebSocket-Protocol: usbnic.1, t.{token}\r\n\r\n".encode()), 400, "not an upgrade"),
        ("HTTP/1.0",
         dict(request=f"GET /api/ws HTTP/1.0\r\nHost: {ip}\r\nOrigin: http://{ip}\r\nUpgrade: websocket\r\n"
                      f"Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                      f"Sec-WebSocket-Protocol: usbnic.1, t.{token}\r\n\r\n".encode()), 400, "not HTTP/1.1"),
    ]
    refused_ok, leaks, detail = 0, [], []
    for name, kw, want, why in cases:
        try:
            wsclient.WsClient(ip, token, **kw).drop()
            got, gwhy, hdrs, body = 101, "", {}, b""
        except wsclient.WsRefused as e:
            got, hdrs, body = e.status, e.headers, e.body
            try:
                gwhy = json.loads(body).get("why", "")
            except ValueError:
                gwhy = ""
        except OSError as e:
            got, gwhy, hdrs, body = repr(e), "", {}, b""
        ok = got == want and gwhy == why
        if want == 426:
            ok &= hdrs.get("sec-websocket-version") == "13"
        if token.encode() in body or any(token in v for v in hdrs.values()):
            leaks.append(name)
        refused_ok += ok
        if not ok:
            detail.append(f"{name}: {got} {gwhy!r}")
    n_host = sum(1 for c in cases if c[3] == "bad host")       # the server's Host check: before the stream's own
    rep.check(f"{len(cases)} bad handshakes each refused with its status and reason (426 with "
              "Sec-WebSocket-Version: 13)", refused_ok == len(cases), "; ".join(detail) or "all as expected")
    rep.check("no refusal echoes the token", not leaks, ", ".join(leaks))
    s1 = ws_info()
    rep.check("a failing handshake never disturbs the open stream: it still answers, no takeover, no close",
              ws_alive(a) and s1["takeovers"] == s0["takeovers"] and s1["closes"] == s0["closes"]
              and s1["refused"] - s0["refused"] == len(cases) - n_host,
              f"refused +{s1['refused'] - s0['refused']}, takeovers +{s1['takeovers'] - s0['takeovers']}, "
              f"closes +{s1['closes'] - s0['closes']}")
    try:
        v = wsclient.WsClient(ip, token, host=f"{host}.local", origin=f"http://{host}.local")
        v.recv_control()
        took = ws_close_code(a)[0]
        rep.check("a valid handshake from <host>.local takes over: the older stream gets close 4000",
                  took == 4000 and ws_info()["takeovers"] == s1["takeovers"] + 1, f"older stream: {took}")
        a = v
    except Exception as e:                                      # noqa: BLE001
        rep.check("valid handshake from <host>.local takes over", False, repr(e))

    # ---- control channel
    a.control({"sub": "no.such.channel"})
    r = a.recv_control()
    rep.check("subscribing to an unknown channel: ok false, the stream stays",
              r == {"sub": "no.such.channel", "ok": False, "why": "unknown channel"} and ws_alive(a), json.dumps(r))
    a.send_frame(wsclient.OP_PING, b"x" * 125)
    _, op, p, masked = a.recv_frame(3)
    rep.check("ping with 125 bytes -> pong with the same bytes, unmasked", op == wsclient.OP_PONG and p == b"x" * 125
              and not masked, f"op {op}, {len(p)} B")

    # ---- the log channel: the ring first, then only new lines; idle = quiet
    lch = ws_ch(hello, "log")
    a.control({"sub": "log"})
    r = a.recv_control()
    first, t_end = b"", time.monotonic() + 3
    while time.monotonic() < t_end:
        try:
            c, text, p = a.recv(0.5)
        except socket.timeout:
            break
        if c == lch:
            first += p
    rep.check("log channel: the ring arrives first (binary)", r.get("ok") is True and b"ws: stream open" in first,
              f"{len(first)} B")
    n = ws_quiet_for(a, lch, 5.0)
    rep.check("log channel on an idle device: quiet for 5 s (the stream does not feed itself)", n == 0,
              f"{n} message(s)")
    req(ip, "GET", "/no-such-page-ws-log-check")
    got, t_end = b"", time.monotonic() + 3
    while b"no-such-page-ws-log-check" not in got and time.monotonic() < t_end:
        try:
            c, _, p = a.recv(0.5)
            if c == lch:
                got += p
        except socket.timeout:
            pass
    rep.check("a new log line arrives on the stream", b"no-such-page-ws-log-check" in got, f"{len(got)} B")
    code = a.close(1000)
    rep.check("close handshake: the device answers close 1000", code == 1000, str(code))

    # ---- protocol violations: each closed with its code, then the TCP connection
    viol = [
        ("an unmasked frame", lambda w: w.send_frame(wsclient.OP_TEXT, b"0{}", mask=False), 1002),
        ("RSV1 set", lambda w: w.send_frame(wsclient.OP_TEXT, b"0{}", rsv=4), 1002),
        ("opcode 3", lambda w: w.send_frame(3, b"0"), 1002),
        ("a ping of 126 bytes", lambda w: w.send_frame(wsclient.OP_PING, b"p" * 126), 1002),
        ("a 16-bit length for 5 bytes", lambda w: w.send_frame(wsclient.OP_BIN, b"0abcd", len_form=16), 1002),
        ("close code 1005 in a frame", lambda w: w.send_frame(wsclient.OP_CLOSE, struct.pack("!H", 1005)), 1002),
        ("text with byte 0x80", lambda w: w.send_frame(wsclient.OP_TEXT, b'0{"sub":"\x80"}'), 1007),
        ("text with a newline", lambda w: w.send_frame(wsclient.OP_TEXT, b'0{"sub":"log"}\n'), 1007),
        ("a 300-byte message", lambda w: w.send_frame(wsclient.OP_BIN, b"1" * 300), 1009),
        ("a fragmented message", lambda w: w.send_frame(wsclient.OP_TEXT, b"0{", fin=False), 1009),
        ("a message on channel 9", lambda w: w.send_text(9, "{}"), 1003),
        ("binary on the control channel", lambda w: w.send_bin(0, b"{}"), 1003),
        ("an unknown command", lambda w: w.control({"x": 1}), 1003),
    ]
    bad = []
    for name, act, want in viol:
        try:
            w = wsclient.WsClient(ip, token)
            w.recv_control()
            act(w)
            code, ended = ws_close_code(w)
        except Exception as e:                                  # noqa: BLE001
            code, ended = repr(e), False
        if code != want or not ended:
            bad.append(f"{name}: {code}{'' if ended else ', TCP still open'}")
    rep.check(f"{len(viol)} protocol violations: each closed with its code (1002/1003/1007/1009), "
              "then the connection ends", not bad, "; ".join(bad) or "all as expected")

    # ---- a page that vanished: the next one opens normally
    try:
        w = wsclient.WsClient(ip, token)
        w.recv_control()
        before = ws_info()
        w.drop()
        time.sleep(0.5)
        w2 = wsclient.WsClient(ip, token)
        w2.recv_control()
        after = ws_info()
        rep.check("a connection reset by the page (no close frame): the next one opens, no takeover needed",
                  ws_alive(w2) and after["takeovers"] == before["takeovers"], f"last_close {after['last_close']!r}")
    except Exception as e:                                      # noqa: BLE001
        rep.check("reconnect after a reset", False, repr(e))
        w2 = wsclient.WsClient(ip, token)
        w2.recv_control()

    # ---- HTTP alongside: the stream holds none of the 5 HTTP slots
    held, ev0 = [], get_info(ip)
    try:
        for _ in range(5):
            k = http.client.HTTPConnection(ip, 80, timeout=5)
            k.request("GET", "/favicon.svg", headers={"Host": ip})
            k.getresponse().read()
            held.append(k)
        held[0].request("GET", "/api/info", headers={"Host": ip})     # asked on a held one: no 6th connection
        ev1 = json.loads(held[0].getresponse().read())
        rep.check("with the stream open, 5 keep-alive HTTP connections are held and served at once "
                  "(the stream holds none of the 5 slots)",
                  ws_alive(w2) and ev1["http_conns"] == 5 and ev1["http_refused"] == ev0["http_refused"]
                  and ev1["http_evicted"] == ev0["http_evicted"],
                  f"http_conns {ev1['http_conns']}, refused +{ev1['http_refused'] - ev0['http_refused']}, "
                  f"evicted +{ev1['http_evicted'] - ev0['http_evicted']}")
    except OSError as e:
        rep.check("5 keep-alive HTTP connections with the stream open", False, repr(e))
    finally:
        for k in held:
            k.close()

    drops = 0
    sch = ws_ch(hello, "probe.stream")
    if app == "probe" and sch:
        w2.control({"sub": "probe.stream"})
        w2.recv_control()
        rates, errs = [], []
        req(ip, "POST", "/api/diag/reset-max", headers={TOKEN_HEADER: token})
        for i in range(runs):
            r = wsclient.stream_run(w2, sch, kb, check_every=8)
            rates.append(r["rate"])
            errs.append(r["seq_errors"] + r["pattern_errors"] + (r["messages"] != kb) + ((r["done"] or {}).get("done") != kb))
            print(f"        stream {i + 1}: {r['rate']:9.0f} B/s  {r['messages']} messages, device {r['done']}")
        i1 = get_info(ip)
        rep.check(f"probe.stream {runs} x {kb} KB: every message, in order, pattern intact", not any(errs), str(errs))
        med = statistics.median(rates)
        rep.check(f"probe.stream median >= {min_ws} B/s", med >= min_ws,
                  f"median {med:.0f} B/s, min {min(rates):.0f}, max {max(rates):.0f}")
        print(f"        during the stream: loop_part_max {i1['loop_part_max']} (11: WebSocket step), "
              f"queued per pass max {i1['ws']['queued_max']} B, lwip_mem_max {i1['lwip_mem_max']}, "
              f"txq_spills {i1['txq_spills']}")
        # HTTP while streaming
        res = {}
        th = threading.Thread(target=lambda: res.update(wsclient.stream_run(w2, sch, kb, check_every=8)))
        th.start()
        ok_http, n_http = 0, 0
        while th.is_alive() and n_http < 200:
            try:
                s, _, _ = req(ip, "GET", "/api/info" if n_http % 2 else "/")
                ok_http += s == 200
            except OSError:
                pass
            n_http += 1
        th.join(60)
        rep.check("page and /api/info answered while streaming; the stream complete and intact",
                  ok_http == n_http and n_http > 0 and res.get("seq_errors") == 0 and res.get("pattern_errors") == 0
                  and res.get("messages") == kb, f"HTTP {ok_http}/{n_http}, stream {res.get('rate', 0):.0f} B/s")

        # an unplug without cutting power: the device leaves the bus and comes back
        w2.control({"sub": "log"})
        w2.recv_control()
        d0 = get_info(ip)
        s, _, b = req(ip, "POST", "/api/diag/usb-reconnect", headers={TOKEN_HEADER: token})
        time.sleep(3)
        back = wait_info(ip, 40)
        if s != 200 or back is None:
            rep.check("usb-reconnect: the device comes back", False, f"{s} {b[:60]!r}")
        else:
            drops = back["tx_drops"] - d0["tx_drops"]
            try:
                n = wsclient.WsClient(ip, token)
                n.recv_control()
                reopened = ws_alive(n)
                n.close()
            except Exception as e:                              # noqa: BLE001
                reopened = repr(e)
            rep.check("USB unplug (usb-reconnect): the stream is ended (last_close 'USB link down'), "
                      "a new one opens after", back["usb_mounts"] > d0["usb_mounts"] and reopened is True
                      and back["ws"]["closes"] > d0["ws"]["closes"] and back["ws"]["last_close"] == "USB link down",
                      f"usb_mounts +{back['usb_mounts'] - d0['usb_mounts']}, last_close {back['ws']['last_close']!r}, "
                      f"reopened {reopened}")
        w2.sock.close()
    else:
        w2.close()

    # ---- liveness: a page that answers nothing is pinged at 15 s, closed at 30 s
    try:
        q = wsclient.WsClient(ip, token)
        q.recv_control()
        t0 = time.monotonic()
        ping_at, code = None, None
        while time.monotonic() - t0 < 40:
            try:
                _, op, _, _ = q.recv_frame(40 - (time.monotonic() - t0))
            except (wsclient.WsClosed, OSError):
                break
            if op == wsclient.OP_PING and ping_at is None:
                ping_at = time.monotonic() - t0
            if op == wsclient.OP_CLOSE:
                code = "close"
                break
        closed_at = time.monotonic() - t0
        q.sock.close()
        rep.check("a silent page: pinged after ~15 s, closed after ~30 s (unanswered ping)",
                  ping_at is not None and 14 <= ping_at <= 17 and code == "close" and 29 <= closed_at <= 33,
                  f"ping at {ping_at and round(ping_at, 1)} s, close at {round(closed_at, 1)} s")
    except Exception as e:                                      # noqa: BLE001
        rep.check("liveness ping and close", False, repr(e))
    return drops


# ---------------------------------------------------------------- reflash

def wait_info(ip, timeout):
    t0 = time.time()
    while time.time() - t0 < timeout:
        try:
            return get_info(ip)
        except (OSError, RuntimeError, ValueError, http.client.HTTPException):
            time.sleep(0.25)
    return None


def test_reflash(rep, ip, uf2):
    rep.section("reflash via software BOOTSEL")
    t0 = time.time()
    r = subprocess.run([os.path.join(ROOT, "tools", "flash.sh"), uf2], capture_output=True, text=True)
    print("        " + (r.stdout + r.stderr).strip().replace("\n", "\n        "))
    rep.check("flash.sh succeeded", r.returncode == 0)
    info = wait_info(ip, 30)
    rep.check("device back after reflash", info is not None and info["uptime_s"] < 60,
              f"{time.time() - t0:.1f} s" + (f", reset_reason {info['reset_reason']}" if info else ""))
    return info


# ---------------------------------------------------------------- firmware update

FW_FIELDS = ("supported", "chip", "board", "app", "version", "slot", "other", "slot_size", "trial",
             "trial_left_s", "window_s", "updating", "blocked", "bytes", "size", "last")


def fw_text(data, off, n):
    return data[off:off + n].split(b"\0")[0].decode("ascii", "replace")


def fw_patch(data, off, n, text, rehash=True):
    """a copy of a .fw with one header text field changed; rehash=False
    leaves the header hash stale (a damaged header)"""
    h = bytearray(data[:512])
    h[off:off + n] = text.encode().ljust(n, b"\0")[:n]
    if rehash:
        h[480:512] = hashlib.sha256(bytes(h[:480])).digest()
    return bytes(h) + data[512:]


def post_fw(ip, data, token, timeout=60):
    """POST /api/fw/update; reads an answer the device sends before the
    body is all sent (a refusal: it answers and closes). (status, dict)"""
    s = socket.create_connection((ip, 80), timeout=timeout)
    try:
        head = (f"POST /api/fw/update HTTP/1.1\r\nHost: {ip}\r\nContent-Length: {len(data)}\r\n"
                f"Connection: close\r\nOrigin: http://{ip}\r\n{TOKEN_HEADER}: {token}\r\n"
                f"Content-Type: application/octet-stream\r\n\r\n")
        s.sendall(head.encode())
        sent = 0
        try:
            while sent < len(data):
                if select.select([s], [], [], 0)[0]:
                    break                           # answered early
                sent += s.send(data[sent:sent + 4096])
        except OSError:
            pass                                    # closed after an early answer
        resp = b""
        try:
            while True:
                b = s.recv(4096)
                if not b:
                    break
                resp += b
        except OSError:
            pass
    finally:
        s.close()
    if not resp.startswith(b"HTTP/"):
        return None, {}
    status = int(resp.split(b" ", 2)[1])
    try:
        return status, json.loads(resp.split(b"\r\n\r\n", 1)[1] or b"{}")
    except ValueError:
        return status, {}


def get_fw(ip):
    s, _, b = req(ip, "GET", "/api/fw", timeout=3)
    return json.loads(b) if s == 200 else None


def fw_update(rep, ip, path, label):
    """tools/fwupdate.py: upload, good start, outcome. Then the slots and
    the reset reason the new image reports."""
    before = get_fw(ip)
    r = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "fwupdate.py"), path, "--ip", ip],
                       capture_output=True, text=True)
    print("        " + (r.stdout + r.stderr).strip().replace("\n", "\n        "))
    fw = get_fw(ip)
    info = get_info(ip)
    with open(path, "rb") as f:
        data = f.read(512)
    want = (fw_text(data, 72, 32), fw_text(data, 104, 48))
    return rep.check(f"update {label}: \"updated\", the new image in the other slot, the old slot empty, "
                     "reset reason \"reset (requested)\"",
                     r.returncode == 0 and fw and (fw["app"], fw["version"]) == want
                     and fw["slot"] != before["slot"] and fw["other"] == "empty"
                     and (fw.get("last") or {}).get("state") == "updated"
                     and info.get("reset_reason") == "reset (requested)",
                     f"{before['app']} {before['slot']} -> {fw and fw['app']} {fw and fw['slot']}, "
                     f"other {fw and fw['other']}, last {fw and (fw.get('last') or {}).get('state')}, "
                     f"reset {info.get('reset_reason')}")


def fw_update_tapster(rep, ip, path, uid, label):
    """An update to tapster, on trial: HID keep-alives (GET_STATUS every
    200 ms, before any HTTP) hold off the buy; meanwhile POST /api/bootsel
    is refused and the HID BOOTLOADER command answers BUSY; the buy comes in
    the first second of HID silence. Needs root (hidraw); None: not run."""
    with open(path, "rb") as f:
        data = f.read()
    before = get_fw(ip)
    s, _, b = req(ip, "GET", "/api/session")
    token = json.loads(b)["token"]
    st, body = post_fw(ip, data, token)
    if st != 200:
        rep.check(f"update {label}: upload accepted", False, f"{st} {body}")
        return True
    t0 = time.time()
    h = None
    while h is None and time.time() - t0 < 60:
        p = tapster_hidraw({"uid": uid}) if time.time() - t0 > 1 else None   # the old one goes first
        try:
            h = TapsterHid(p) if p else None
        except OSError as e:
            if e.errno in (13, 1):              # no permission: not root
                print(f"  SKIP  tapster on trial: {p} not writable (run as root); plain update instead")
                return None
        if h is None:
            time.sleep(0.05)
    if h is None:
        rep.check(f"update {label}: tapster HID interface back", False, "not found in 60 s")
        return True
    stop = time.time() + 6
    answered = n = 0
    bootsel = hid_boot = trial_seen = None
    try:
        while time.time() < stop:
            answered += h.cmd(TP_CMD_GET_STATUS) is not None
            last_ka = time.time()
            n += 1
            if n == 5:                          # ~1 s in: the good-start request, then the refusals
                f = get_fw(ip)
                trial_seen = f and f["trial"]
                s, _, b = req(ip, "GET", "/api/session")
                tok = json.loads(b)["token"]
                s, _, b = req(ip, "POST", "/api/bootsel", headers={TOKEN_HEADER: tok}, body=b"x")
                bootsel = (s, json.loads(b or b"{}").get("why", ""))
                hid_boot = h.cmd(TP_CMD_BOOTLOADER, TP_BOOTLOADER_MAGIC.to_bytes(4, "little"))
            time.sleep(0.2)
        held = get_fw(ip)
    finally:
        h.close()
    quiet = last_ka
    f = None
    while time.time() - quiet < 10:
        f = get_fw(ip)
        if f and not f["trial"]:
            break
        time.sleep(0.1)
    bought_after = time.time() - quiet
    rep.check("tapster on trial, HID keep-alives every 200 ms: POST /api/bootsel refused (409, trial), "
              "HID BOOTLOADER answers BUSY, the buy held off while they run",
              trial_seen and bootsel and bootsel[0] == 409 and "trial" in bootsel[1] and hid_boot == TP_BUSY
              and held and held["trial"] and answered == n,
              f"bootsel {bootsel}, HID BOOTLOADER {hid_boot}, still on trial after 6 s: {held and held['trial']}, "
              f"{answered}/{n} keep-alives answered")
    info = get_info(ip)
    return rep.check(f"update {label}: bought in the first HID gap (1-2 s after the last keep-alive), \"updated\", "
                     "the old slot empty",
                     f and not f["trial"] and 0.9 <= bought_after <= 2.0 and f["slot"] != before["slot"]
                     and f["other"] == "empty" and (f.get("last") or {}).get("state") == "updated"
                     and f["app"] == fw_text(data, 72, 32) and info.get("reset_reason") == "reset (requested)",
                     f"bought {bought_after:.2f} s after, {before['app']} {before['slot']} -> {f and f['app']} "
                     f"{f and f['slot']}, other {f and f['other']}, last {f and (f.get('last') or {}).get('state')}")


def test_fwupdate(rep, ip, info, token, paths):
    """--fw A.fw B.fw: the update API. /api/fw, files for another board or
    chip and a damaged header refused with nothing changed, then an update
    to the file that differs from what runs and back to the other. An
    update to tapster also checks the trial against a HID client (root)."""
    rep.section("firmware update (/api/fw, refusals, there and back)")
    fw = get_fw(ip)
    rep.check("/api/fw: every field, A/B layout supported, the device's chip and board, nothing under way",
              fw is not None and all(k in fw for k in FW_FIELDS) and fw["supported"] is True
              and fw["chip"] == info["chip"] and fw["board"] == info["board"] and fw["slot"] in ("A", "B")
              and fw["trial"] is False and fw["updating"] is False and fw["blocked"] is None
              and fw["window_s"] == 120,
              "missing " + ",".join(k for k in FW_FIELDS if fw is None or k not in fw) if fw is None or
              any(k not in fw for k in FW_FIELDS) else
              f"{fw['app']} {fw['version']} slot {fw['slot']}, other {fw['other']}, blocked {fw['blocked']}")
    if not fw or not fw.get("supported"):
        return
    files = []
    for p in paths:
        with open(p, "rb") as f:
            files.append((p, f.read()))
    for p, d in files:
        if d[:8] != b"USBNICFW" or fw_text(d, 40, 32) != info["board"]:
            rep.check(f"{os.path.basename(p)} is a .fw for {info['board']}", False, fw_text(d, 40, 32))
            return
    cur = (fw["app"], fw["version"])
    there = [f for f in files if (fw_text(f[1], 72, 32), fw_text(f[1], 104, 48)) != cur]
    if not there:
        rep.check("one of the --fw files differs from the running firmware", False, f"running {cur}")
        return
    there = there[0]
    back = [f for f in files if f is not there][0]
    _, d = there

    other_chip = "rp2040" if info["chip"] != "rp2040" else "rp2350"
    for label, bad, codes, word in (
            ("a file for another board", fw_patch(d, 40, 32, "not-" + info["board"]), (422,), "board"),
            ("a file for another chip", fw_patch(d, 24, 16, other_chip), (422,), "chip"),
            ("a damaged header (stale header hash)", fw_patch(d, 72, 32, "xx", rehash=False), (400,), "hash")):
        i0 = get_info(ip)
        st, body = post_fw(ip, bad, token)
        time.sleep(0.5)
        i1, f1 = get_info(ip), get_fw(ip)
        why = body.get("why", "")
        rep.check(f"{label}: refused ({'/'.join(map(str, codes))}, the reason names the {word}), "
                  "nothing changed (no restart, record and slots as before)",
                  st in codes and word in why.lower() and i1["uptime_s"] >= i0["uptime_s"]
                  and f1["slot"] == fw["slot"] and f1["other"] == "empty" and f1["updating"] is False
                  and (f1.get("last") or {}).get("seq") == (fw.get("last") or {}).get("seq"),
                  f"{st} {why!r}, uptime {i0['uptime_s']} -> {i1['uptime_s']} s")

    label = f"to {fw_text(d, 72, 32)} {fw_text(d, 104, 48)}"
    if fw_text(d, 72, 32) == "tapster":
        ok = fw_update_tapster(rep, ip, there[0], info["uid"], label)
        if ok is None:
            ok = fw_update(rep, ip, there[0], label)
    else:
        ok = fw_update(rep, ip, there[0], label)
    if ok:
        fw_update(rep, ip, back[0], f"back to {fw_text(back[1], 72, 32)} {fw_text(back[1], 104, 48)}")


# ---------------------------------------------------------------- main

# What the safety net in main() releases when the run ends, however it ends.
RUN = {"ip": None, "hidraw": None, "reflashing": False}


def safety_release():
    """Last step of every run (normal end, failure, exception, Ctrl-C,
    SIGTERM): cancel the job and, on tapster, ABORT all tips over HID, then
    check the tip is released. A second Ctrl-C does not cut it short."""
    if not RUN["ip"] or RUN["reflashing"]:
        return
    old = signal.signal(signal.SIGINT, signal.SIG_IGN)
    try:
        token = None
        try:
            s, _, b = req(RUN["ip"], "GET", "/api/session", timeout=3)
            token = json.loads(b).get("token") if s == 200 else None
        except Exception:  # noqa: BLE001: the release below still tries HID
            pass
        print("\n[release: end of run]")
        release_device(RUN["ip"], token, RUN["hidraw"])
    finally:
        signal.signal(signal.SIGINT, old)


def _interrupt(signum, frame):
    raise KeyboardInterrupt


def main():
    for sig in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, _interrupt)
    try:
        return checks()
    except KeyboardInterrupt:
        print("\ninterrupted")
        return 130
    finally:
        safety_release()


def checks():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ip", help="device address (default: found from this PC's addresses)")
    ap.add_argument("--kb", type=int, default=2048, help="transfer size in KB (default 2048)")
    ap.add_argument("--runs", type=int, default=5, help="throughput runs, median reported (default 5)")
    ap.add_argument("--min-down", type=int, default=400000, help="download floor, B/s")
    ap.add_argument("--min-up", type=int, default=300000, help="upload floor, B/s")
    ap.add_argument("--skip-throughput", action="store_true")
    ap.add_argument("--min-ws", type=int, default=400000, help="WebSocket stream floor, B/s (plan: 400 KB/s)")
    ap.add_argument("--skip-stall", action="store_true", help="skip the 25 s stalled-connection test")
    ap.add_argument("--reflash", metavar="UF2", help="finish with a software-BOOTSEL reflash of UF2")
    ap.add_argument("--fw", nargs=2, metavar=("A.fw", "B.fw"),
                    help="also test firmware update: refusals, then an update to the file that differs "
                         "from the running firmware and back to the other (both for this board)")
    ap.add_argument("--json", metavar="FILE", help="write results as JSON")
    ap.add_argument("--live-tip", action="store_true",
                    help="tapster: the tip is armed and these tests tap the panel on purpose "
                         "(prints what it does first). Without it, nothing is tapped on an armed tip")
    a = ap.parse_args()

    if not a.ip:
        for _ in range(30):                     # a link may still be coming up
            found = find_devices()
            if found:
                break
            time.sleep(0.5)
        if len(found) != 1:
            print("no usbnic link found on this PC" if not found else
                  f"several usbnic links ({', '.join(found)}): pass --ip")
            return 2
        a.ip = found[0]
    rep = Report()
    info = wait_info(a.ip, 10)
    if info is None:
        print(f"no usbnic device answering at {a.ip}")
        return 2
    RUN["ip"] = a.ip
    if info.get("app", {}).get("name") == "tapster":
        RUN["hidraw"] = tapster_hidraw(info)
    print(f"device: {info['hostname']} {info['board']} ({info['chip']}) fw {info['fw_variant']} "
          f"{info['fw_build']}, NCM profile {info['ncm_profile']}")
    start = info
    global TOKEN_HEADER, ALIAS
    s, _, b = req(a.ip, "GET", "/api/session")
    if s == 200:
        sess = json.loads(b)
        TOKEN_HEADER = sess.get("token_header", TOKEN_HEADER)
        ALIAS = sess.get("alias", ALIAS)
    test_link(rep, a.ip, info)
    token = test_page(rep, a.ip, info)
    mp = MemPeaks(a.ip, token)
    test_dns(rep, a.ip, info)
    test_mdns(rep, a.ip, info)
    if token:
        test_csrf(rep, a.ip, info, token)
    mp.mark("link, page, dns, mdns, csrf")
    stall_ran = False
    ws_drops = 0
    app = info.get("app", {}).get("name", "probe")   # phase 1 firmware: probe
    if own_server(a.ip):
        test_http_server(rep, a.ip, info)
        mp.mark("http server")
        if token and not a.skip_stall and app == "probe":
            test_http_stall(rep, a.ip, token)
            stall_ran = True
            mp.mark("stall")
        if token and own_server(a.ip) and "api" in info:
            if app == "probe":
                test_actions(rep, a.ip, token)
                test_tcp_service(rep, a.ip, token)
            elif app == "wsled":
                test_wsled(rep, a.ip, token)
            elif app == "tapster":
                test_tapster(rep, a.ip, info, token, a.live_tip)
            elif app == "can":
                test_page_can(rep, a.ip, info, token)
                test_can(rep, a.ip, info, token)
            else:
                print(f"  SKIP  app tests (no tests for app '{app}')")
            mp.mark("actions")
            ws_drops = test_ws(rep, a.ip, info, token, app, a.min_ws, min(a.kb, 4096), a.runs)
            mp.mark("websocket")
            test_page_shell(rep, a.ip, info)
            ws_drops += test_page_live(rep, a.ip, info, token, app)
            mp.mark("page live")
            mp.mark("page shell (browser)")
    tp = None
    if not a.skip_throughput and app == "probe":    # uses probe's /api/source and /api/sink
        tp = test_throughput(rep, a.ip, a.kb, a.runs, a.min_down, a.min_up, token)
        mp.mark("throughput")
    end = get_info(a.ip)
    rep.section("device counters after the run")
    rep.check("no pbuf allocation failures", end.get("pbuf_fail", 0) == 0, f"pbuf_fail={end.get('pbuf_fail')}")
    if "log_irq_drops" in end:
        rep.check("no LOG() from interrupt context", end["log_irq_drops"] == 0, f"log_irq_drops={end['log_irq_drops']}")
    # counters are per boot: compare with the start of this run; the stall
    # test aborts one upload on purpose
    if app == "probe":
        expected = app_n(info, "sink_aborts") + (1 if stall_ran else 0)
        rep.check("no unexpected aborted uploads", app_n(end, "sink_aborts") == expected,
                  f"sink_aborts={app_n(end, 'sink_aborts')}, expected {expected}")
    # TX never drops on a timeout. The counter also counts frames lwIP sends
    # while USB is not ready yet (at boot: DHCP/mDNS/ARP before the host
    # selects the data interface), so check only the change during this run.
    d = end.get("tx_drops", 0) - start.get("tx_drops", 0) - ws_drops
    rep.check("no TX drops during the run", d == 0, f"+{d}" + (f" (and {ws_drops} while the device was "
              "off the bus for usb-reconnect: expected)" if ws_drops else ""))
    print(f"        tx_drops={end.get('tx_drops')} in total: frames sent before USB was ready "
          f"(boot, re-enumeration), not drops under load; txq_max={end.get('txq_max')}")
    print(f"        lwip_mem_max={end.get('lwip_mem_max')} usb_stalls={end.get('usb_stalls')}")
    if mp.ok:
        size = end.get("lwip_mem_avail", 0)
        print(f"        lwIP heap peak per section (of {size} B), C heap arena:")
        for p in mp.peaks:
            print(f"          {p['section']:30s} {p['lwip_mem_max']:6d}   {p['heap_arena']}")
        peak = max(p["lwip_mem_max"] for p in mp.peaks)
        rep.check(f"lwIP heap keeps >= {MEM_MARGIN} B free for DHCP/DNS/ARP", peak <= size - MEM_MARGIN,
                  f"peak {peak} of {size} B")
    if a.fw and token:
        test_fwupdate(rep, a.ip, end, token, a.fw)
        if info.get("app", {}).get("name") == "tapster":
            RUN["hidraw"] = tapster_hidraw(get_info(a.ip))     # re-enumerated
    if a.reflash:
        RUN["reflashing"] = True                # the device reboots: nothing left to release
        test_reflash(rep, a.ip, a.reflash)

    n, f = len(rep.results), len(rep.failed)
    print(f"\n{n - f}/{n} checks passed" + ("" if not f else ": FAILED " + ", ".join(r["check"] for r in rep.failed)))
    if a.json:
        with open(a.json, "w") as fp:
            json.dump({"device": {k: info[k] for k in ("hostname", "board", "chip", "fw_variant", "fw_build", "ncm_profile")},
                       "throughput": tp, "mem_peaks": mp.peaks, "results": rep.results, "counters_after": end}, fp, indent=1)
    return 1 if f else 0


if __name__ == "__main__":
    sys.exit(main())
