#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Minimal WebSocket client for a usbnic device (Python 3 standard library
only; Linux and Windows). Used by hosttest.py, and on its own:

  wsclient.py 10.x.y.1 --kb 4096      throughput: probe's probe.stream channel
  wsclient.py 10.x.y.1 --log          follow the device log (Ctrl-C ends)

The device's stream (usbnic/ws.h): GET /api/ws with Host, Origin and the
per-boot token as a subprotocol ("usbnic.1", "t.<token>"). Every message
starts with its channel's tag, '0' + the channel number; '0' is the control
channel (JSON text).
"""
import argparse
import base64
import hashlib
import json
import os
import socket
import struct
import sys
import time

GUID = b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
OP_CONT, OP_TEXT, OP_BIN, OP_CLOSE, OP_PING, OP_PONG = 0, 1, 2, 8, 9, 10


class WsRefused(Exception):
    def __init__(self, status, headers, body):
        super().__init__(f"handshake refused: {status} {body[:80]!r}")
        self.status, self.headers, self.body = status, headers, body


class WsClosed(Exception):
    """the device closed the stream: code (None without a close frame)"""
    def __init__(self, code, reason=b""):
        super().__init__(f"closed by the device: {code} {reason!r}")
        self.code, self.reason = code, reason


def session(ip, timeout=5):
    """GET /api/session: the token (and the rest) as a dict"""
    s = socket.create_connection((ip, 80), timeout=timeout)
    try:
        s.sendall(f"GET /api/session HTTP/1.1\r\nHost: {ip}\r\nConnection: close\r\n\r\n".encode())
        data = b""
        while True:
            b = s.recv(4096)
            if not b:
                break
            data += b
    finally:
        s.close()
    head, _, body = data.partition(b"\r\n\r\n")
    if not head.startswith(b"HTTP/1.1 200"):
        raise RuntimeError(f"/api/session: {head[:40]!r}")
    return json.loads(body)


def read_head(sock, timeout):
    """an HTTP response head and whatever followed it in the same reads"""
    sock.settimeout(timeout)
    data = b""
    while b"\r\n\r\n" not in data:
        b = sock.recv(4096)
        if not b:
            raise ConnectionError(f"closed during the handshake after {data[:80]!r}")
        data += b
        if len(data) > 16384:
            raise ConnectionError("response head too long")
    head, _, rest = data.partition(b"\r\n\r\n")
    lines = head.decode("latin-1").split("\r\n")
    status = int(lines[0].split(" ")[1])
    headers = {}
    for ln in lines[1:]:
        k, _, v = ln.partition(":")
        headers[k.strip().lower()] = v.strip()
    return status, headers, rest


class WsClient:
    def __init__(self, ip, token, origin=None, host=None, protocols=None, key=None, version="13",
                 extra=None, timeout=5, rcvbuf=None, path="/api/ws", request=None, port=80):
        """Open the stream. protocols/origin/host/key/version/extra replace the
        defaults (tests of the checks); origin=False leaves Origin out, and
        likewise protocols=False and version=False. request: send these bytes
        instead of building the request. port: another server (hosttest drives
        headless Chromium over its DevTools WebSocket with this class). Raises WsRefused on a non-101."""
        self.ip = ip
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        if rcvbuf:
            self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, rcvbuf)
        self.sock.settimeout(timeout)
        self.sock.connect((ip, port))
        self.buf = b""
        self.key = key or base64.b64encode(os.urandom(16)).decode()
        if request is None:
            h = [f"GET {path} HTTP/1.1", f"Host: {host or ip}", "Upgrade: websocket", "Connection: Upgrade"]
            if version is not False:
                h.append(f"Sec-WebSocket-Version: {version}")
            h.append(f"Sec-WebSocket-Key: {self.key}")
            if origin is not False:
                h.append(f"Origin: {origin or 'http://' + ip}")
            if protocols is not False:
                h.append("Sec-WebSocket-Protocol: " + (protocols or f"usbnic.1, t.{token}"))
            h += list(extra or [])
            request = ("\r\n".join(h) + "\r\n\r\n").encode()
        self.sock.sendall(request)
        status, headers, rest = read_head(self.sock, timeout)
        if status != 101:
            body = rest
            n = int(headers.get("content-length", "0") or 0)
            try:
                while len(body) < n:
                    b = self.sock.recv(4096)
                    if not b:
                        break
                    body += b
            except OSError:
                pass
            self.sock.close()
            raise WsRefused(status, headers, body)
        want = base64.b64encode(hashlib.sha1(self.key.encode() + GUID).digest()).decode()
        if headers.get("sec-websocket-accept") != want:
            self.sock.close()
            raise ConnectionError(f"bad Sec-WebSocket-Accept {headers.get('sec-websocket-accept')!r}")
        self.headers = headers
        self.protocol = headers.get("sec-websocket-protocol")
        self.buf = rest

    # ---- sending (client frames are masked unless a test says otherwise)
    def send_frame(self, op, payload=b"", fin=True, mask=True, rsv=0, len_form=None):
        b0 = (0x80 if fin else 0) | (rsv & 7) << 4 | (op & 15)
        n = len(payload)
        form = len_form or (7 if n < 126 else 16 if n < 65536 else 64)
        m = 0x80 if mask else 0
        if form == 7:
            hdr = struct.pack("!BB", b0, m | n)
        elif form == 16:
            hdr = struct.pack("!BBH", b0, m | 126, n)
        else:
            hdr = struct.pack("!BBQ", b0, m | 127, n)
        if mask:
            k = os.urandom(4)
            payload = bytes(c ^ k[i & 3] for i, c in enumerate(payload))
            hdr += k
        self.sock.sendall(hdr + payload)

    def send_text(self, ch, s):
        self.send_frame(OP_TEXT, (str(ch) + s).encode())

    def send_bin(self, ch, b):
        self.send_frame(OP_BIN, str(ch).encode() + b)

    def control(self, obj):
        self.send_text(0, json.dumps(obj, separators=(",", ":")))

    # ---- receiving
    def _need(self, n, deadline):
        while len(self.buf) < n:
            left = deadline - time.monotonic()
            if left <= 0:
                raise socket.timeout("timed out")
            self.sock.settimeout(left)
            b = self.sock.recv(65536)
            if not b:
                raise WsClosed(None)
            self.buf += b

    def recv_frame(self, timeout=5.0):
        """(fin, op, payload, masked) of the next frame"""
        deadline = time.monotonic() + timeout
        self._need(2, deadline)
        b0, b1 = self.buf[0], self.buf[1]
        n, off = b1 & 0x7F, 2
        if n == 126:
            self._need(4, deadline)
            n, off = struct.unpack("!H", self.buf[2:4])[0], 4
        elif n == 127:
            self._need(10, deadline)
            n, off = struct.unpack("!Q", self.buf[2:10])[0], 10
        masked = bool(b1 & 0x80)
        if masked:
            off += 4
        self._need(off + n, deadline)
        payload = self.buf[off:off + n]
        self.buf = self.buf[off + n:]
        return bool(b0 & 0x80), b0 & 15, payload, masked

    def recv(self, timeout=5.0, pong=True):
        """next data message as (channel, is_text, payload bytes after the
        tag); answers pings, raises WsClosed on a close frame"""
        deadline = time.monotonic() + timeout
        while True:
            fin, op, p, _ = self.recv_frame(max(0.001, deadline - time.monotonic()))
            if op == OP_PING:
                if pong:
                    self.send_frame(OP_PONG, p)
                continue
            if op == OP_PONG:
                continue
            if op == OP_CLOSE:
                code = struct.unpack("!H", p[:2])[0] if len(p) >= 2 else None
                raise WsClosed(code, p[2:])
            return p[0] - 0x30, op == OP_TEXT, p[1:]

    def recv_control(self, timeout=5.0):
        """the next control-channel message (other channels' messages are skipped)"""
        deadline = time.monotonic() + timeout
        while True:
            ch, text, p = self.recv(max(0.001, deadline - time.monotonic()))
            if ch == 0:
                return json.loads(p)

    def close(self, code=1000, wait=2.0):
        """close handshake: returns the device's close code (None if none came)"""
        got = None
        try:
            self.send_frame(OP_CLOSE, struct.pack("!H", code))
            deadline = time.monotonic() + wait
            while True:
                _, op, p, _ = self.recv_frame(max(0.001, deadline - time.monotonic()))
                if op == OP_CLOSE:
                    got = struct.unpack("!H", p[:2])[0] if len(p) >= 2 else 1005
                    break
        except (OSError, WsClosed):
            pass
        self.sock.close()
        return got

    def drop(self):
        """end the TCP connection with a reset, no close frame (a crashed page)"""
        lg = struct.pack("HH", 1, 0) if os.name == "nt" else struct.pack("ii", 1, 0)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, lg)
        self.sock.close()


# ---------------------------------------------------------------- probe.stream

def mix32(x):
    x &= 0xFFFFFFFF
    x ^= x >> 16
    x = (x * 0x7FEB352D) & 0xFFFFFFFF
    x ^= x >> 15
    x = (x * 0x846CA68B) & 0xFFFFFFFF
    x ^= x >> 16
    return x


def stream_message(seq):
    """what probe.stream sends as message seq (apps/probe/probe.c)"""
    return struct.pack("<I", seq) + struct.pack("<255I", *(mix32((seq << 8 | i) & 0xFFFFFFFF) for i in range(1, 256)))


def stream_run(ws, ch, kb, timeout=60.0, check_every=1):
    """probe.stream: kb messages of 1 KB; returns a dict with the rate
    (bytes/s, first to last message), sequence errors, pattern errors
    (every check_every-th message, checked after the run so the check does
    not slow the reading) and the device's done line"""
    ws.send_text(ch, json.dumps({"kb": kb}, separators=(",", ":")))
    seq_err = 0
    t_first = t_last = None
    n = 0
    done = None
    keep = []
    deadline = time.monotonic() + timeout
    while done is None:
        c, text, p = ws.recv(max(0.001, deadline - time.monotonic()))
        if c != ch:
            continue
        if text:
            done = json.loads(p)
            break
        now = time.monotonic()
        if t_first is None:
            t_first = now
        t_last = now
        if len(p) != 1024 or struct.unpack("<I", p[:4])[0] != n:
            seq_err += 1
        elif n % check_every == 0:
            keep.append((n, p))
        n += 1
    pat_err = sum(1 for i, p in keep if p != stream_message(i))
    span = (t_last - t_first) if t_first is not None and t_last > t_first else 0
    rate = (n - 1) * 1024 / span if span and n > 1 else 0
    return {"messages": n, "seq_errors": seq_err, "pattern_errors": pat_err, "rate": rate, "done": done}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("ip")
    ap.add_argument("--kb", type=int, default=0, help="probe.stream: N KB, rate and checks")
    ap.add_argument("--log", action="store_true", help="follow the device log")
    a = ap.parse_args()
    tok = session(a.ip)["token"]
    ws = WsClient(a.ip, tok)
    hello = ws.recv_control()
    print("hello:", hello)
    if a.kb:
        if "probe.stream" not in hello.get("channels", []):
            print("no probe.stream channel (not the probe app)")
            return 2
        ch = hello["channels"].index("probe.stream") + 1
        ws.control({"sub": "probe.stream"})
        print("sub:", ws.recv_control())
        r = stream_run(ws, ch, a.kb, check_every=1)
        print(f"{r['messages']} messages, {r['rate'] / 1000:.1f} KB/s, sequence errors {r['seq_errors']}, "
              f"pattern errors {r['pattern_errors']}, device: {r['done']}")
        ws.close()
        return 0 if not r["seq_errors"] and not r["pattern_errors"] and r["messages"] == a.kb else 1
    if a.log:
        ch = hello["channels"].index("log") + 1
        ws.control({"sub": "log"})
        try:
            while True:
                c, _, p = ws.recv(timeout=3600)
                if c == ch:
                    sys.stdout.write(p.decode("utf-8", "replace"))
                    sys.stdout.flush()
        except KeyboardInterrupt:
            pass
        ws.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
