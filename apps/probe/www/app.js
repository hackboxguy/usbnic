// SPDX-License-Identifier: Apache-2.0
// probe page: throughput (T9), CSRF self-test (T10), results JSON. The shell
// (session, device table, proxy check, log, actions, bootsel) is /usbnic.js.
'use strict';
(async function () {
  const u = await usbnic.start({title: 'USB-NIC Probe', rows: [
    ['app.source_runs', 'Download tests'], ['app.sink_runs', 'Upload tests'],
    ['app.sink_aborts', 'Upload aborts'], ['app.consume_runs', 'Data-source tests']]});
  const {$, el, showRows} = u;
  u.onInfo((j) => {
    const ul = $('dnsother');
    ul.textContent = '';
    (j.dns_other_last || []).forEach((n) => ul.appendChild(el('li', n)));
    if (!ul.childNodes.length) ul.appendChild(el('li', '(none yet)', 'hint'));
    updateResults();
  });

  // ---- results JSON ----
  const FIELDS = ['r_os', 'r_edr', 'r_vpn', 'r_browser', 'r_driver', 'r_notes'];
  $('r_browser').value = navigator.userAgent;
  function updateResults() {
    const res = {
      collected_at: new Date().toISOString(),
      page_url: location.href,
      naming_method: u.method,
      proxy_check: u.proxyState,
      user_agent: navigator.userAgent,
      host: {},
      throughput: tpResults,
      csrf: csrfResults,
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
    $('copied').textContent = ok ? 'copied' : 'copy failed: select the text below manually';
  });

  // ---- T9 throughput ----
  const tpResults = {};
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
  function busy(on) { ['tp_down', 'tp_up', 'csrf_run'].forEach((id) => { $(id).disabled = on; }); }

  $('tp_down').addEventListener('click', async () => {
    const kb = +$('tp_kb').value; busy(true);
    showRows('tp_res', [['Download', 'running ' + kb + ' KB…']]);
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
      showRows('tp_res', [
        ['Download (total)', kBps + ' KiB/s = ' + Math.round(n / ms) + ' kB/s (' + n + ' bytes in ' + Math.round(ms) + ' ms)'],
        ['Time to first byte', Math.round(ttfb) + ' ms (headers after ' + Math.round(tHdr - t0) + ' ms)', ttfb < 100 ? 'pass' : 'fail'],
        ['Transfer rate (first → last byte)', streamKBps + ' KiB/s = ' + Math.round(n / xferMs) + ' kB/s', streamKBps >= 450 ? 'pass' : 'fail'],
        ['CRC32', cg.toString(16) + (ok ? ' = expected' : ' ≠ expected ' + ce.toString(16)), ok ? 'pass' : 'fail'],
        ['T9 download (transfer ≥ 450 KiB/s, CRC OK)', tpResults.download.pass ? 'PASS' : 'FAIL', tpResults.download.pass ? 'pass' : 'fail']]);
    } catch (e) { showRows('tp_res', [['Download', 'error: ' + e.message, 'fail']]); }
    busy(false); updateResults();
  });

  $('tp_up').addEventListener('click', async () => {
    const kb = +$('tp_kb').value, work = +$('tp_work').value; busy(true);
    showRows('tp_res', [['Upload', 'running ' + kb + ' KB, work ' + work + ' us/KB…']]);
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
      showRows('tp_res', [['Upload', kBps + ' KB/s browser-side, ' + j.kBps + ' KB/s device-side (' + j.bytes + ' bytes)', kBps >= 400 ? 'pass' : 'fail'],
        ['Device saw all bytes', ok ? 'yes' : 'NO', ok ? 'pass' : 'fail'],
        ['T9 upload (≥ 400 KB/s)', ok && kBps >= 400 ? 'PASS' : 'FAIL', ok && kBps >= 400 ? 'pass' : 'fail']]);
    } catch (e) { showRows('tp_res', [['Upload', 'error: ' + e.message, 'fail']]); }
    busy(false); updateResults();
  });

  // ---- T10 CSRF self-test ----
  const csrfResults = {};
  const CSRF_CHECKS = ['same_origin_token', 'no_token', 'wrong_token', 'cross_origin_simple', 'cross_origin_preflight'];
  async function rejects() { const r = await fetch('/api/info', {cache: 'no-store'}); return (await r.json()).csrf_reject; }
  async function post(url, opts) {
    try { const r = await fetch(url, Object.assign({method: 'POST', body: 'x', cache: 'no-store'}, opts));
      return {status: r.status, type: r.type}; }
    catch (e) { return {error: e.name + ': ' + e.message}; }
  }
  $('csrf_run').addEventListener('click', async () => {
    for (const k of Object.keys(csrfResults)) delete csrfResults[k];   /* fresh run */
    busy(true);
    const rows = [];
    const other = /^\d+\.\d+\.\d+\.\d+(:\d+)?$/.test(location.host) ? 'http://' + u.boot.alias : 'http://' + u.boot.ip;
    const T = {[u.boot.token_header]: u.boot.token};
    let r, before, after, ok;

    r = await post('/api/csrf-check', {headers: T});
    ok = r.status === 200; rows.push(['1. same origin + token', JSON.stringify(r) + ' (expect 200)', ok ? 'pass' : 'fail']); csrfResults.same_origin_token = {r, ok};

    before = await rejects();
    r = await post('/api/csrf-check', {});
    after = await rejects();
    ok = r.status === 403 && after === before + 1; rows.push(['2. same origin, no token', JSON.stringify(r) + ' (expect 403)', ok ? 'pass' : 'fail']); csrfResults.no_token = {r, ok};

    r = await post('/api/csrf-check', {headers: {[u.boot.token_header]: 'deadbeef'}});
    ok = r.status === 403; rows.push(['3. same origin, wrong token', JSON.stringify(r) + ' (expect 403)', ok ? 'pass' : 'fail']); csrfResults.wrong_token = {r, ok};

    before = await rejects();
    r = await post(other + '/api/csrf-check', {mode: 'no-cors'});
    after = await rejects();
    ok = r.type === 'opaque' ? after === before + 1 : !!r.error;
    rows.push(['4. cross origin (' + other + '), simple POST', JSON.stringify(r) + ', device rejects +' + (after - before) + ' (expect 403 on device or blocked)', ok ? 'pass' : 'fail']);
    csrfResults.cross_origin_simple = {target: other, r, device_rejects: after - before, ok};

    before = await rejects();
    r = await post(other + '/api/csrf-check', {mode: 'cors', headers: T});
    after = await rejects();
    ok = !!r.error && after === before;   /* preflight must fail, POST never reaches the device */
    rows.push(['5. cross origin + token header (needs preflight)', JSON.stringify(r) + ', device saw ' + (after - before) + ' (expect network error, 0)', ok ? 'pass' : 'fail']);
    csrfResults.cross_origin_preflight = {target: other, r, ok};

    /* verdict over the five checks only (not over a previous run's "pass") */
    const all = CSRF_CHECKS.every((k) => csrfResults[k] && csrfResults[k].ok);
    csrfResults.pass = all;
    rows.push(['T10', all ? 'PASS' : 'FAIL', all ? 'pass' : 'fail']);
    showRows('csrf_res', rows);
    busy(false); updateResults();
  });

})();
