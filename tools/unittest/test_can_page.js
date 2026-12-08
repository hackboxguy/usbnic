// SPDX-License-Identifier: Apache-2.0
// Unit test of apps/can/www/canview.js (node, no packages): the can page's
// view logic. Batches come from an encoder written here from the format in
// apps/can/can_view.h (not from canview.js), then: decoding (times across
// 2^32 µs, flags, RTR, extended IDs, every malformed shape refused), the
// per-ID table (one row per ID and direction, the period, the row cap), the
// 5000-frame trace (ring, newest first, filter), the text formats, the ID
// filter syntax, and flat memory over many frames.
//   node test_can_page.js path/to/canview.js
'use strict';
const fs = require('fs');
const vm = require('vm');

let checks = 0, failures = 0;
function check(ok, what) {
  checks++;
  if (!ok) { failures++; console.log('FAIL ' + what); }
}

const ctx = {console, Math, JSON, String, Array, Map, Error, DataView, Uint8Array, Uint32Array, Float64Array,
  parseInt, Number};
ctx.globalThis = ctx;
vm.createContext(ctx);
vm.runInContext(fs.readFileSync(process.argv[2], 'utf8'), ctx, {filename: 'canview.js'});
const C = ctx.usbnicCan;
const U8 = ctx.Uint8Array;                // the file's own realm (instanceof)

// ---- an encoder from the format description ----
// frames: {t, id, ext, rtr, tx, dlc, data:[..]}; all within 2^32 µs of the first
function encode(frames, flags = 0) {
  const t0 = frames.length ? frames[0].t : 0;
  const hi = Math.floor(t0 / 2 ** 32);
  const out = [1, flags, frames.length & 255, frames.length >> 8];
  const u32 = (v) => { out.push(v & 255, (v >>> 8) & 255, (v >>> 16) & 255, (v >>> 24) & 255); };
  u32(hi);
  for (const f of frames) {
    u32(f.t % 2 ** 32);
    u32((f.id | (f.rtr ? 1 << 29 : 0) | (f.ext ? 1 << 30 : 0) | (f.tx ? 2 ** 31 : 0)) >>> 0);
    out.push(f.dlc);
    if (!f.rtr) for (let i = 0; i < f.dlc; i++) out.push(f.data[i]);
  }
  return U8.from(out);
}
function decodeAll(b) {
  const fr = [];
  const flags = C.decode(b, (t, id, fl, dlc, buf, off) => fr.push({t, id, ext: !!(fl & C.F_EXT),
    rtr: !!(fl & C.F_RTR), tx: !!(fl & C.F_TX), dlc, data: Array.from(buf.subarray(off, off + ((fl & C.F_RTR) ? 0 : dlc)))}));
  return {flags, fr};
}
let seed = 12345;
const rnd = (n) => { seed = (seed * 1103515245 + 12345) % 2147483648; return seed % n; };
function randomFrame(t) {
  const ext = rnd(3) === 0, rtr = rnd(7) === 0, dlc = rnd(9);
  return {t, id: ext ? rnd(0x20000000) : rnd(0x800), ext, rtr, tx: rnd(2) === 1, dlc,
    data: rtr ? [] : Array.from({length: dlc}, () => rnd(256))};
}
const same = (a, b) => JSON.stringify(a) === JSON.stringify(b);

// ---- decode ----
{
  let ok = true, n = 0;
  for (let round = 0; round < 300; round++) {
    // starts near 2^32 multiples so that batches cross the wrap
    let t = (rnd(5) + 1) * 2 ** 32 - rnd(2000000) + (round % 3 ? 0 : 2 ** 32 - 1 - rnd(10));
    const frames = [];
    const count = rnd(82);
    for (let i = 0; i < count; i++) { frames.push(randomFrame(t)); t += rnd(3000); }
    const flags = rnd(4);
    const d = decodeAll(encode(frames, flags));
    if (d.flags !== flags || !same(d.fr, frames.map((f) => ({...f, data: f.rtr ? [] : f.data})))) ok = false;
    n += count;
  }
  check(ok, 'decode: 300 random batches (std/ext, RTR, TX, DLC 0-8, across 2^32 µs) round trip');
  check(n > 10000, 'decode: enough frames in the round trip (' + n + ')');
}
{
  const f = [{t: 2 ** 32 - 1, id: 0x7ff, ext: false, rtr: false, tx: false, dlc: 1, data: [9]},
    {t: 2 ** 32, id: 0x1fffffff, ext: true, rtr: false, tx: true, dlc: 0, data: []},
    {t: 2 ** 32 + 5, id: 0, ext: false, rtr: true, tx: false, dlc: 8, data: []}];
  const d = decodeAll(encode(f));
  check(d.fr[1].t === 2 ** 32 && d.fr[2].t === 2 ** 32 + 5, 'decode: a frame after the 32-bit wrap gets the next t_hi');
  check(d.fr[1].id === 0x1fffffff && d.fr[1].ext && d.fr[1].tx, 'decode: largest extended ID, TX bit');
  check(d.fr[2].rtr && d.fr[2].dlc === 8 && d.fr[2].data.length === 0, 'decode: RTR with DLC 8 carries no data');
  const full = encode(Array.from({length: 81}, (_, i) => ({t: i, id: i, ext: false, rtr: false, tx: false, dlc: 8,
    data: [1, 2, 3, 4, 5, 6, 7, 8]})));
  check(full.length === 8 + 81 * 17 && full.length <= 1400 && decodeAll(full).fr.length === 81,
    'decode: a full batch (81 eight-byte frames, ' + full.length + ' B)');
  check(decodeAll(encode([])).fr.length === 0, 'decode: an empty batch');
}
{
  const good = encode([{t: 10, id: 0x123, ext: false, rtr: false, tx: false, dlc: 2, data: [1, 2]}]);
  const bad = [];
  bad.push(['type 2', (() => { const b = good.slice(); b[0] = 2; return b; })()]);
  bad.push(['under 8 bytes', good.slice(0, 7)]);
  bad.push(['count larger than the frames', (() => { const b = good.slice(); b[2] = 2; return b; })()]);
  bad.push(['cut in the data', good.slice(0, good.length - 1)]);
  bad.push(['cut in a frame header', good.slice(0, 12)]);
  bad.push(['bytes after the last frame', U8.from([...good, 0])]);
  bad.push(['DLC 9', (() => { const b = U8.from([...good, 0]); b[16] = 9; return b; })()]);
  bad.push(['not a byte array', 'abc']);
  for (const [what, b] of bad) {
    let threw = false;
    try { C.decode(b, () => {}); } catch (e) { threw = true; }
    check(threw, 'decode refuses: ' + what);
  }
  // every truncation of a random batch is refused or decodes to a prefix, never throws anything else
  const fr = Array.from({length: 20}, (_, i) => randomFrame(1000 + i));
  const b = encode(fr);
  let ok = true;
  for (let n = 0; n < b.length; n++) {
    try { C.decode(b.slice(0, n), () => {}); ok = false; } catch (e) { if (!(e instanceof ctx.Error)) ok = false; }
  }
  check(ok, 'decode: every truncation of a 20-frame batch is refused');
}

// ---- View: messages, status, flags, bad batches ----
{
  const v = new C.View();
  v.message('{"type":"status","view_drops":3,"echo_drops":1}');
  v.message(encode([{t: 1, id: 1, ext: false, rtr: false, tx: false, dlc: 0, data: []}], C.B_VIEW_LOST));
  v.message(encode([{t: 2, id: 1, ext: false, rtr: false, tx: true, dlc: 0, data: []}], C.B_ECHO_LOST | C.B_VIEW_LOST));
  v.message(U8.from([7, 7, 7]));
  v.message('not json');
  check(v.status && v.status.view_drops === 3, 'view: the status message is kept');
  check(v.frames === 2 && v.batches === 2 && v.flaggedView === 2 && v.flaggedEcho === 1 && v.bad === 2,
    'view: frames, batches, flagged batches and bad messages counted');
}

// ---- Table ----
{
  const t = new C.Table();
  const b = U8.from([1, 2, 3, 4, 5, 6, 7, 8]);
  for (let i = 0; i < 100; i++) t.add(1e6 + i * 10000, 0x123, 0, 8, b, 0);       // every 10 ms, RX
  for (let i = 0; i < 10; i++) t.add(2e6 + i * 100000, 0x123, C.F_TX, 2, b, 2);  // every 100 ms, TX
  t.add(5e6, 0x123, C.F_EXT, 0, b, 0);                                            // extended 0x123
  t.add(6e6, 0x100, C.F_RTR, 4, b, 0);
  const rows = t.sorted();
  check(rows.length === 4, 'table: one row per ID, direction and format (' + rows.length + ')');
  check(same(rows.map((r) => [r.id, r.ext, r.tx]), [[0x100, false, false], [0x123, false, false],
    [0x123, false, true], [0x123, true, false]]), 'table: sorted by ID, standard first, RX before TX');
  const rx = rows[1], tx = rows[2];
  check(rx.count === 100 && Math.abs(rx.period - 10000) < 1, 'table: count and period (10 ms) of a steady ID');
  check(tx.count === 10 && Math.abs(tx.period - 100000) < 1 && C.fmtRate(tx.period) === '10',
    'table: the TX row has its own period and rate');
  check(rx.last === 1e6 + 99 * 10000 && rx.dlc === 8 && C.fmtData(rx.data, 0, rx.dlc, rx.rtr) ===
    '01 02 03 04 05 06 07 08', 'table: last time, DLC and data');
  check(C.fmtData(tx.data, 0, tx.dlc, tx.rtr) === '03 04', 'table: the TX row keeps its own data');
  check(rows[0].rtr && C.fmtData(rows[0].data, 0, rows[0].dlc, rows[0].rtr) === 'RTR', 'table: RTR shown as RTR');
  // a period that changes is followed within a few frames
  for (let i = 1; i <= 20; i++) t.add(rx.last + 20000, 0x123, 0, 8, b, 0);
  check(Math.abs(rx.period - 20000) < 2000, 'table: the period follows a change (' + Math.round(rx.period) + ')');
  // the cap
  const c = new C.Table(50);
  for (let i = 0; i < 80; i++) c.add(i, i, 0, 0, b, 0);
  c.add(100, 3, 0, 0, b, 0);
  check(c.rows.size === 50 && c.other === 30 && c.rows.get(C.Table.keyOf(3, 0)).count === 2,
    'table: at most max rows; further IDs counted in other');
  c.clear();
  check(c.rows.size === 0 && c.other === 0 && c.added, 'table: clear');
}

// ---- Trace ----
{
  const tr = new C.Trace(100);
  const b = U8.from([0xde, 0xad, 0xbe, 0xef, 0, 0, 0, 0]);
  for (let i = 0; i < 250; i++) tr.add(i * 1000, i, i % 2 ? C.F_TX : 0, 4, b, 0);
  check(tr.size() === 100 && tr.total === 250, 'trace: a ring of n, total counted');
  const nw = tr.newest(1000);
  check(nw.length === 100 && tr.id[nw[0]] === 249 && tr.id[nw[99]] === 150, 'trace: newest first, oldest kept is total-n');
  const tx = tr.newest(5, (id, fl) => !!(fl & C.F_TX));
  check(same(tx.map((i) => tr.id[i]), [249, 247, 245, 243, 241]), 'trace: a filter (TX only), at most max');
  const f = C.parseFilter('F0-F2, 0xF9');
  check(same(tr.newest(100, (id) => f.match(id)).map((i) => tr.id[i]), [249, 242, 241, 240]),
    'trace: an ID filter with a range');
  check(tr.line(nw[0]) === '0.249000  TX  0F9       4  DE AD BE EF', 'trace: line format (' + tr.line(nw[0]) + ')');
  const cp = tr.copy();
  tr.add(999999, 1, 0, 0, b, 0);
  check(cp.total === 250 && tr.total === 251 && cp.id[cp.newest(1)[0]] === 249, 'trace: a copy does not move on');
  tr.clear();
  check(tr.size() === 0 && tr.newest(10).length === 0, 'trace: clear');
  const ex = new C.Trace();
  ex.add(0, 0x1abcdef, C.F_EXT | C.F_RTR, 3, b, 0);
  check(ex.n === 5000 && ex.line(0) === '0.000000  RX  01ABCDEF  3  RTR', 'trace: 5000 by default; extended RTR line');
}

// ---- text and filter ----
{
  check(C.fmtId(0x5, false) === '005' && C.fmtId(0x5, true) === '00000005' && C.fmtId(0x7ff, false) === '7FF',
    'fmtId: 3 digits standard, 8 extended');
  check(C.fmtTime(0) === '0.000000' && C.fmtTime(1234567890) === '1234.567890' &&
    C.fmtTime(2 ** 32 + 1) === '4294.967297', 'fmtTime: seconds to the µs');
  check(C.fmtPeriod(0) === '' && C.fmtPeriod(1234) === '1.23 ms' && C.fmtPeriod(25000) === '25.0 ms' &&
    C.fmtPeriod(2500000) === '2.50 s', 'fmtPeriod');
  check(C.fmtRate(125) === '8000' && C.fmtRate(400000) === '2.5' && C.fmtRate(4e6) === '0.25', 'fmtRate');
  const ok = (s, yes, no) => { const f = C.parseFilter(s); return !f.why && yes.every((i) => f.match(i)) && no.every((i) => !f.match(i)); };
  check(C.parseFilter('').match === null && C.parseFilter('   ').match === null, 'filter: empty means all');
  check(ok('123', [0x123], [0x124, 0x122]), 'filter: one ID');
  check(ok('7e0-7EF;100 0x200', [0x7e0, 0x7ef, 0x100, 0x200], [0x7df, 0x7f0, 0x101]), 'filter: ranges, separators, 0x');
  check(ok('18DAF110', [0x18daf110], [0x18daf111]), 'filter: extended ID');
  for (const s of ['12G', '-5', '200-100', '20000000', '1-2-3', '<b>'])
    check(!!C.parseFilter(s).why, 'filter refuses ' + JSON.stringify(s));
}

// ---- memory stays flat: a long run keeps n frames and a bounded table ----
{
  const v = new C.View({traceMax: 5000, tableMax: 1024});
  let t = 0;
  for (let k = 0; k < 2000; k++) {
    const fr = Array.from({length: 81}, (_, i) => ({...randomFrame((t += 125)), id: (k * 81 + i) % 3000, ext: false}));
    v.message(encode(fr));
  }
  check(v.frames === 162000 && v.trace.size() === 5000 && v.table.rows.size === 1024 && v.table.other > 0,
    'long run: 162 000 frames, trace 5000, table capped at 1024 rows (' + v.table.rows.size + ', other ' + v.table.other + ')');
}

console.log(checks + ' checks, ' + failures + ' failed');
process.exit(failures ? 1 : 0);
