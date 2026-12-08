// SPDX-License-Identifier: Apache-2.0
// can page: the live view's logic, no DOM (the page draws; the node unit test
// tools/unittest/test_can_page.js runs this file as it is).
//
// The device sends the view as binary batches on the channel can.frames
// (apps/can/can_view.h): an 8-byte header (u8 type 1, u8 flags: bit 0 view
// frames lost, bit 1 TX echoes lost, since the previous batch; u16 count;
// u32 t_hi), then per frame u32 t_lo (µs), u32 id and flags (bits 0-28 id,
// 29 RTR, 30 extended, 31 sent by the board), u8 DLC, the data (none for
// RTR). A frame's time is (t_hi + (t_lo < the batch's first t_lo)) * 2^32 +
// t_lo, in µs since the device started. All little-endian.
//
// Nothing here allocates per frame: frames go straight into the per-ID
// table (one entry per ID and direction, at most TABLE_MAX of them) and the
// trace (a ring of the last TRACE_MAX frames in typed arrays), so memory
// stays flat however long the page runs.
'use strict';
(function (root) {
  const F_EXT = 1, F_RTR = 2, F_TX = 4;           // frame flags as kept here
  const B_VIEW_LOST = 1, B_ECHO_LOST = 2;         // batch flags from the device
  const TRACE_MAX = 5000, TABLE_MAX = 1024;
  const HEX = [];
  for (let i = 0; i < 256; i++) HEX.push((i < 16 ? '0' : '') + i.toString(16).toUpperCase());

  // one batch: frame(t, id, fl, dlc, bytes, dataOffset) per frame; returns
  // the batch flags. Throws on anything malformed (nothing of it is trusted).
  function decode(b, frame) {
    if (!(b instanceof Uint8Array) || b.length < 8 || b[0] !== 1) throw new Error('not a frame batch');
    const dv = new DataView(b.buffer, b.byteOffset, b.byteLength);
    const flags = b[1], count = dv.getUint16(2, true), hi = dv.getUint32(4, true);
    let o = 8, lo0 = 0;
    for (let i = 0; i < count; i++) {
      if (o + 9 > b.length) throw new Error('batch too short');
      const lo = dv.getUint32(o, true), idf = dv.getUint32(o + 4, true), dlc = b[o + 8];
      if (i === 0) lo0 = lo;
      const rtr = (idf >>> 29) & 1, n = rtr ? 0 : dlc;
      if (dlc > 8) throw new Error('DLC over 8');
      if (o + 9 + n > b.length) throw new Error('batch too short');
      const t = (hi + (lo < lo0 ? 1 : 0)) * 4294967296 + lo;
      frame(t, idf & 0x1fffffff, ((idf >>> 30) & 1 ? F_EXT : 0) | (rtr ? F_RTR : 0) | (idf >>> 31 ? F_TX : 0),
        dlc, b, o + 9);
      o += 9 + n;
    }
    if (o !== b.length) throw new Error('batch longer than its frames');
    return flags;
  }

  // ---- one row per ID and direction ----
  function Table(max) {
    this.max = max || TABLE_MAX;
    this.clear();
  }
  Table.prototype.clear = function () {
    this.rows = new Map();
    this.other = 0;                 // frames of IDs beyond max (counted, no row)
    this.added = true;              // the set of rows changed: the page re-sorts
  };
  Table.keyOf = (id, fl) => id + (fl & F_EXT ? 0x20000000 : 0) + (fl & F_TX ? 0x40000000 : 0);
  Table.prototype.add = function (t, id, fl, dlc, b, off) {
    const k = Table.keyOf(id, fl);
    let r = this.rows.get(k);
    if (!r) {
      if (this.rows.size >= this.max) { this.other++; return; }
      r = {key: k, id, ext: !!(fl & F_EXT), tx: !!(fl & F_TX), count: 0, last: 0, period: 0,
        rtr: false, dlc: 0, data: new Uint8Array(8), dirty: true};
      this.rows.set(k, r);
      this.added = true;
    } else {
      const d = t - r.last;          // the period: smoothed, follows a change within ~10 frames
      r.period = r.count > 1 ? r.period * 0.875 + d * 0.125 : d;
    }
    r.count++;
    r.last = t;
    r.rtr = !!(fl & F_RTR);
    r.dlc = dlc;
    if (!r.rtr) for (let i = 0; i < dlc; i++) r.data[i] = b[off + i];
    r.dirty = true;
  };
  // rows by ID, standard before extended, received before sent
  Table.prototype.sorted = function () {
    return Array.from(this.rows.values()).sort((a, b) => (a.ext - b.ext) || (a.id - b.id) || (a.tx - b.tx));
  };

  // ---- the last n frames ----
  function Trace(n) {
    this.n = n || TRACE_MAX;
    this.t = new Float64Array(this.n);
    this.id = new Uint32Array(this.n);
    this.fl = new Uint8Array(this.n);
    this.dlc = new Uint8Array(this.n);
    this.d = new Uint8Array(this.n * 8);
    this.total = 0;
  }
  Trace.prototype.clear = function () { this.total = 0; };
  Trace.prototype.size = function () { return Math.min(this.total, this.n); };
  Trace.prototype.add = function (t, id, fl, dlc, b, off) {
    const i = this.total % this.n;
    this.t[i] = t; this.id[i] = id; this.fl[i] = fl; this.dlc[i] = dlc;
    if (!(fl & F_RTR)) for (let k = 0; k < dlc; k++) this.d[i * 8 + k] = b[off + k];
    this.total++;
  };
  // slots of the newest frames first that match(id, fl), at most max
  Trace.prototype.newest = function (max, match) {
    const out = [], stop = Math.max(0, this.total - this.n);
    for (let k = this.total - 1; k >= stop && out.length < max; k--) {
      const i = k % this.n;
      if (!match || match(this.id[i], this.fl[i])) out.push(i);
    }
    return out;
  };
  Trace.prototype.copy = function () {
    const c = new Trace(this.n);
    c.t.set(this.t); c.id.set(this.id); c.fl.set(this.fl); c.dlc.set(this.dlc); c.d.set(this.d);
    c.total = this.total;
    return c;
  };
  Trace.prototype.line = function (i) {
    const fl = this.fl[i];
    return fmtTime(this.t[i]) + '  ' + (fl & F_TX ? 'TX' : 'RX') + '  ' +
      fmtId(this.id[i], fl & F_EXT).padEnd(8) + '  ' + this.dlc[i] + '  ' +
      fmtData(this.d, i * 8, this.dlc[i], fl & F_RTR);
  };

  // ---- text ----
  function fmtId(id, ext) { return id.toString(16).toUpperCase().padStart(ext ? 8 : 3, '0'); }
  function fmtData(b, off, dlc, rtr) {
    if (rtr) return 'RTR';
    let s = '';
    for (let i = 0; i < dlc; i++) s += (i ? ' ' : '') + HEX[b[off + i]];
    return s;
  }
  function fmtTime(t) {               // seconds since the device started, to the µs
    const s = Math.floor(t / 1e6), us = t - s * 1e6;
    return s + '.' + String(us).padStart(6, '0');
  }
  function fmtPeriod(us) {
    if (!us) return '';
    return us >= 1e6 ? (us / 1e6).toFixed(2) + ' s' : (us / 1000).toFixed(us < 1e4 ? 2 : 1) + ' ms';
  }
  function fmtRate(us) {
    if (!us) return '';
    const r = 1e6 / us;
    return r >= 10 ? String(Math.round(r)) : r.toFixed(r >= 1 ? 1 : 2);
  }

  // "123, 7E0-7EF, 18DAF110": IDs and ranges, hex. Returns {match(id) | null
  // for all} or {why}.
  function parseFilter(text) {
    const s = String(text).trim();
    if (!s) return {match: null};
    const parts = s.split(/[\s,;]+/).filter(Boolean), ranges = [];
    for (const p of parts) {
      const m = /^(?:0x)?([0-9a-f]{1,8})(?:-(?:0x)?([0-9a-f]{1,8}))?$/i.exec(p);
      if (!m) return {why: '"' + p.slice(0, 20) + '" is not a hex ID or range (e.g. 123, 7E0-7EF)'};
      const a = parseInt(m[1], 16), b = m[2] === undefined ? a : parseInt(m[2], 16);
      if (a > 0x1fffffff || b > 0x1fffffff) return {why: p.slice(0, 20) + ' is beyond 1FFFFFFF'};
      if (b < a) return {why: p.slice(0, 20) + ': the range goes backwards'};
      ranges.push([a, b]);
    }
    return {match: (id) => ranges.some((r) => id >= r[0] && id <= r[1])};
  }

  // ---- the page's state: everything the view has received ----
  function View(opts = {}) {
    this.table = new Table(opts.tableMax);
    this.trace = new Trace(opts.traceMax);
    this.frames = 0;                 // frames decoded on this page
    this.batches = 0;
    this.flaggedView = 0;            // batches marked "view frames lost before this one"
    this.flaggedEcho = 0;            // batches marked "TX echoes lost before this one"
    this.bad = 0;                    // batches that did not decode
    this.status = null;              // the device's last status message
    this.add = (t, id, fl, dlc, b, off) => {
      this.frames++;
      this.table.add(t, id, fl, dlc, b, off);
      this.trace.add(t, id, fl, dlc, b, off);
    };
  }
  // a message on can.frames: string (status JSON) or Uint8Array (a batch)
  View.prototype.message = function (data) {
    if (typeof data === 'string') {
      let m;
      try { m = JSON.parse(data); } catch (e) { this.bad++; return; }
      if (m && m.type === 'status') this.status = m;
      return;
    }
    try {
      const f = decode(data, this.add);
      this.batches++;
      if (f & B_VIEW_LOST) this.flaggedView++;
      if (f & B_ECHO_LOST) this.flaggedEcho++;
    } catch (e) {
      this.bad++;
    }
  };
  View.prototype.clear = function () {
    this.table.clear();
    this.trace.clear();
  };

  root.usbnicCan = {decode, Table, Trace, View, fmtId, fmtData, fmtTime, fmtPeriod, fmtRate, parseFilter,
    F_EXT, F_RTR, F_TX, B_VIEW_LOST, B_ECHO_LOST, TRACE_MAX, TABLE_MAX};
})(typeof window !== 'undefined' ? window : globalThis);
