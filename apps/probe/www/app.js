// SPDX-License-Identifier: Apache-2.0
// probe page: throughput (T9), probe's test actions, results JSON. The shell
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

})();
