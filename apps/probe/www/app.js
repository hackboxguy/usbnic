// SPDX-License-Identifier: Apache-2.0
// probe page: throughput (T9), the stream test and the live log (/usbnic-ws.js),
// probe's test actions, results JSON. The shell
// (header, job banner, toasts) is /usbnic.js; the CSRF self-test, log and
// device details are on /system.
'use strict';
(async function () {
  const u = await usbnic.start();
  const {$, el, kv} = u;
  const tpResults = {};
  const STATS = [['source_runs', 'Download tests'], ['sink_runs', 'Upload tests'],
    ['sink_aborts', 'Upload aborts'], ['consume_runs', 'Data-source tests']];
  u.onInfo((j) => {
    const a = j.app || {}, box = $('stats');
    box.textContent = '';
    STATS.forEach(([k, label]) => {
      const d = el('div', null, 'stat');
      d.appendChild(el('div', label, 'k')); d.appendChild(el('div', String(a[k]), 'v'));
      box.appendChild(d);
    });
    updateResults();
  });
  u.actionsList($('actions'));

  // ---- results JSON ----
  const FIELDS = ['r_os', 'r_edr', 'r_vpn', 'r_browser', 'r_driver', 'r_notes'];
  $('r_browser').value = navigator.userAgent;
  function updateResults() {
    const c = u.store.get('csrf', null);
    const res = {
      collected_at: new Date().toISOString(),
      page_url: location.href,
      naming_method: u.method,
      proxy_check: u.proxyState,
      user_agent: navigator.userAgent,
      host: {},
      throughput: tpResults,
      csrf: c && c.nonce === u.boot.nonce ? Object.assign({run_at: c.at}, c.results) : 'not run in this browser since the device booted (see /system)',
      device: u.info,
    };
    FIELDS.forEach((f) => { res.host[f.slice(2)] = $(f).value; });
    $('results').textContent = JSON.stringify(res, null, 2);
  }
  FIELDS.forEach((f) => $(f).addEventListener('input', updateResults));

  // navigator.clipboard needs a secure context (https or localhost), which
  // http://<device> is not, so fall back to selecting + execCommand.
  $('copy').addEventListener('click', async () => {
    updateResults();
    const text = $('results').textContent;
    let ok = false;
    if (navigator.clipboard && window.isSecureContext) {
      try { await navigator.clipboard.writeText(text); ok = true; } catch (e) { /* fall back */ }
    }
    if (!ok) {
      const ta = el('textarea');
      ta.value = text;
      document.body.appendChild(ta);
      ta.select();
      try { ok = document.execCommand('copy'); } catch (e) { ok = false; }
      ta.remove();
    }
    if (ok) u.toast('Results copied.');
    else u.toast('Copy failed: open "Show the JSON" and select the text.', 'err');
  });

  // ---- T9 throughput ----
  function mix32(x) {
    x ^= x >>> 16; x = Math.imul(x, 0x7feb352d);
    x ^= x >>> 15; x = Math.imul(x, 0x846ca68b);
    x ^= x >>> 16;
    return x >>> 0;
  }
  const CRC_T = (() => { const t = new Uint32Array(256);
    for (let n = 0; n < 256; n++) { let c = n; for (let k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >>> 1) : c >>> 1; t[n] = c >>> 0; }
    return t; })();
  function crc32(u8) { let c = 0xFFFFFFFF; for (let i = 0; i < u8.length; i++) c = CRC_T[(c ^ u8[i]) & 0xFF] ^ (c >>> 8); return (c ^ 0xFFFFFFFF) >>> 0; }
  function expected(len) {
    const u8 = new Uint8Array(len);
    for (let w = 0; w * 4 < len; w++) { const v = mix32(w);
      for (let b = 0; b < 4 && w * 4 + b < len; b++) u8[w * 4 + b] = (v >>> (8 * b)) & 0xFF; }
    return u8;
  }
  function busy(on) { ['tp_down', 'tp_up'].forEach((id) => { $(id).disabled = on; }); }

  $('tp_down').addEventListener('click', async () => {
    const kb = +$('tp_kb').value; busy(true);
    kv($('tp_res'), [['Download', 'running ' + kb + ' KB…']]);
    try {
      const t0 = performance.now();
      const r = await fetch('/api/source?kb=' + kb, {cache: 'no-store'});
      const tHdr = performance.now();
      const reader = r.body.getReader();
      const got = new Uint8Array(kb * 1024 + 16);
      let n = 0, tFirst = 0;
      for (;;) {
        const {done, value} = await reader.read();
        if (done) break;
        if (!tFirst) tFirst = performance.now();
        if (n + value.length <= got.length) got.set(value, n);
        n += value.length;
      }
      const tEnd = performance.now();
      const ms = tEnd - t0, ttfb = (tFirst || tEnd) - t0, xferMs = Math.max(1, tEnd - (tFirst || t0));
      const body = got.subarray(0, Math.min(n, got.length));
      const exp = expected(kb * 1024);
      const cg = crc32(body), ce = crc32(exp);
      const ok = n === exp.length && cg === ce;
      const kBps = Math.round(n / 1024 / (ms / 1000));             /* incl. request + first byte */
      const streamKBps = Math.round(n / 1024 / (xferMs / 1000));   /* first byte -> last byte */
      tpResults.download = {kb, bytes: n, ms: Math.round(ms), ttfb_ms: Math.round(ttfb), headers_ms: Math.round(tHdr - t0),
        kBps, stream_kBps: streamKBps, crc_got: cg.toString(16), crc_expected: ce.toString(16), ok, pass: ok && streamKBps >= 450};
      kv($('tp_res'), [
        ['Download (total)', kBps + ' KiB/s = ' + Math.round(n / ms) + ' kB/s (' + n + ' bytes in ' + Math.round(ms) + ' ms)'],
        ['Time to first byte', Math.round(ttfb) + ' ms (headers after ' + Math.round(tHdr - t0) + ' ms)', ttfb < 100 ? 'pass' : 'fail'],
        ['Transfer rate (first → last byte)', streamKBps + ' KiB/s = ' + Math.round(n / xferMs) + ' kB/s', streamKBps >= 450 ? 'pass' : 'fail'],
        ['CRC32', cg.toString(16) + (ok ? ' = expected' : ' ≠ expected ' + ce.toString(16)), ok ? 'pass' : 'fail'],
        ['T9 download (transfer ≥ 450 KiB/s, CRC OK)', tpResults.download.pass ? 'PASS' : 'FAIL', tpResults.download.pass ? 'pass' : 'fail']]);
    } catch (e) { kv($('tp_res'), [['Download', 'error: ' + e.message, 'fail']]); }
    busy(false); updateResults();
  });

  $('tp_up').addEventListener('click', async () => {
    const kb = +$('tp_kb').value, work = +$('tp_work').value; busy(true);
    kv($('tp_res'), [['Upload', 'running ' + kb + ' KB, work ' + work + ' us/KB…']]);
    try {
      const body = new Uint8Array(kb * 1024);
      for (let i = 0; i < body.length; i += 65536) crypto.getRandomValues(body.subarray(i, Math.min(i + 65536, body.length)));
      const t0 = performance.now();
      const r = await fetch('/api/sink?work=' + work, {method: 'POST', body, cache: 'no-store',
        headers: {'Content-Type': 'application/octet-stream', [u.boot.token_header]: u.boot.token}});
      const j = await r.json();
      const ms = performance.now() - t0;
      const kBps = Math.round(body.length / 1024 / (ms / 1000));
      const ok = r.ok && j.bytes === body.length;
      tpResults['upload_work_' + work] = {kb, bytes: body.length, ms: Math.round(ms), kBps, device: j, ok, pass: ok && kBps >= 400};
      kv($('tp_res'), [['Upload', kBps + ' KB/s browser-side, ' + j.kBps + ' KB/s device-side (' + j.bytes + ' bytes)', kBps >= 400 ? 'pass' : 'fail'],
        ['Device saw all bytes', ok ? 'yes' : 'NO', ok ? 'pass' : 'fail'],
        ['T9 upload (≥ 400 KB/s)', ok && kBps >= 400 ? 'PASS' : 'FAIL', ok && kBps >= 400 ? 'pass' : 'fail']]);
    } catch (e) { kv($('tp_res'), [['Upload', 'error: ' + e.message, 'fail']]); }
    busy(false); updateResults();
  });

  // ---- the live stream (/usbnic-ws.js): the device log and the stream test ----
  let st = null;                          // the stream test running, or null
  const live = usbnic.stream(u, {status: $('live'), onState: (state) => {
    if (st && state !== 'open') finish({done: null, ms: null, waits: null, why: 'the stream ended: ' + state});
  }});
  window.usbnicLive = live;               // for scripts and the browser test (hosttest)

  // log: the ring first, then every new line; shown as text only, at most LOG_MAX lines
  const LOG_MAX = 500;
  const lines = [];
  let part = '', dropped = 0, drawPending = false;
  const dec = new TextDecoder('utf-8');
  function drawLog() {
    drawPending = false;
    const pre = $('lg');
    const atEnd = pre.scrollTop + pre.clientHeight >= pre.scrollHeight - 4;
    pre.textContent = lines.join('\n');
    $('lg_count').textContent = lines.length + ' lines' + (dropped ? ', ' + dropped + ' older ones dropped' : '');
    if ($('lg_follow').checked && atEnd) pre.scrollTop = pre.scrollHeight;
  }
  live.channel('log', (data) => {
    const t = part + dec.decode(data, {stream: true});
    const parts = t.split('\n');
    part = parts.pop();
    parts.forEach((l) => lines.push(l.replace(/\r$/, '')));
    if (lines.length > LOG_MAX) { dropped += lines.length - LOG_MAX; lines.splice(0, lines.length - LOG_MAX); }
    if (!drawPending) { drawPending = true; requestAnimationFrame(drawLog); setTimeout(() => drawPending && drawLog(), 250); }
  });
  live.logLines = () => lines.slice();
  $('lg_clear').addEventListener('click', () => { lines.length = 0; dropped = 0; drawLog(); });

  // stream test: N x 1 KB, each a u32 sequence number and words mix32(seq << 8 | i), i = 1..255
  const stream = live.channel('probe.stream', (data) => {
    if (!st) return;
    if (typeof data === 'string') {                        // {"done":N,"ms":T,"waits":W}
      let d; try { d = JSON.parse(data); } catch (e) { return; }
      finish(d);
      return;
    }
    if (!st.first) st.first = performance.now();
    const n = data.length;
    if (n !== 1024) { st.bad++; st.n++; return; }
    const v = new DataView(data.buffer, data.byteOffset, n);
    const seq = v.getUint32(0, true);
    if (seq !== st.n) st.seqErr++;
    for (let i = 1; i < 256; i++) {
      if (v.getUint32(4 * i, true) !== mix32(((seq << 8) | i) >>> 0)) { st.bad++; break; }
    }
    st.n++;
  });
  function finish(d) {
    const ms = performance.now() - st.t0, xfer = Math.max(1, performance.now() - (st.first || st.t0));
    const kBps = Math.round(st.n / (ms / 1000)), streamKBps = Math.round(st.n / (xfer / 1000));
    const ok = st.n === st.kb && d.done === st.kb && !st.seqErr && !st.bad;
    const pass = ok && streamKBps >= 400;
    tpResults.ws_stream = {kb: st.kb, messages: st.n, ms: Math.round(ms), kBps, stream_kBps: streamKBps,
      seq_errors: st.seqErr, pattern_errors: st.bad, device: d, ok, pass};
    kv($('st_res'), [
      ['Stream (total)', kBps + ' KB/s (' + st.n + ' messages in ' + Math.round(ms) + ' ms)'],
      ['Transfer rate (first → last message)', streamKBps + ' KB/s', streamKBps >= 400 ? 'pass' : 'fail'],
      ['Messages in order, bytes as sent', ok ? 'yes' : 'NO: ' + st.seqErr + ' out of order, ' + st.bad + ' damaged, ' +
        st.n + ' of ' + st.kb + ' received', ok ? 'pass' : 'fail'],
      ['Device', d.why || d.ms + ' ms, waited for room ' + d.waits + ' times', d.why ? 'fail' : undefined],
      ['Stream test (≥ 400 KB/s, every message intact)', pass ? 'PASS' : 'FAIL', pass ? 'pass' : 'fail']]);
    $('st_res').dataset.result = pass ? 'pass' : 'fail';
    st = null;
    $('st_run').disabled = false;
    updateResults();
  }
  $('st_run').addEventListener('click', () => {
    if (live.state !== 'open' || stream.ok !== true) {
      u.toast('The live stream is not open' + (stream.why ? ': ' + stream.why : '') + '.', 'err');
      return;
    }
    const kb = +$('st_kb').value;
    st = {kb, n: 0, seqErr: 0, bad: 0, t0: performance.now(), first: 0};
    $('st_run').disabled = true;
    delete $('st_res').dataset.result;
    kv($('st_res'), [['Stream', 'running ' + kb + ' KB…']]);
    if (!stream.send(JSON.stringify({kb}))) { st = null; $('st_run').disabled = false; u.toast('Sending failed.', 'err'); }
  });
  live.channelState = () => ({log: live.channels.get('log').ok, stream: stream.ok});

})();
