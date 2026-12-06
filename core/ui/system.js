// SPDX-License-Identifier: Apache-2.0
// /system: firmware, network, log, flight recorder, CSRF self-test, bootloader,
// diagnostics. The core's page, the same for every app; apps add nothing here.
'use strict';
(async function () {
  const u = await usbnic.start({page: 'system'});
  const {$, el, kv} = u;
  const yn = (b) => (b ? 'yes' : 'no');

  // ---- identity, network, counters ----
  const COUNTERS = [
    ['uptime_s', 'Uptime (s)'], ['reset_reason', 'Reset reason'], ['usb_config', 'USB configuration'],
    ['usb_mounts', 'USB mounts'], ['ncm_profile', 'NCM profile'],
    ['ncm_req_ok', 'NCM requests answered'], ['ncm_req_stall', 'NCM requests stalled'],
    ['dhcp_leases', 'DHCP leases'], ['dns_q_total', 'DNS queries'],
    ['dns_q_own', 'DNS own name'], ['dns_q_other', 'DNS other names'],
    ['mdns_rx', 'mDNS packets rx'], ['ipv6_drops', 'IPv6 frames dropped'],
    ['http_reqs', 'HTTP requests'], ['http_conns', 'HTTP connections'], ['http_stalled', 'HTTP stalled (closed)'],
    ['http_evicted', 'HTTP idle connections closed for new ones'], ['http_refused', 'HTTP connections refused'],
    ['rx_pkts', 'RX frames'], ['tx_pkts', 'TX frames'],
    ['tx_drops', 'TX drops'], ['txq_max', 'TX queue peak'], ['pbuf_fail', 'pbuf alloc fails'],
    ['lwip_mem_used', 'lwIP heap used'], ['lwip_mem_max', 'lwIP heap peak'],
    ['csrf_ok', 'CSRF accepted'], ['csrf_reject', 'CSRF rejected'],
    ['bb_session', 'Recorder boot session'], ['bb_writes', 'Recorder writes']];
  const NET = {down: 'down', usb_mounted: 'USB mounted, no link', link_up: 'link up, no lease yet', leased: 'leased'};
  let bbShown = -1;
  u.onInfo((j) => {
    const line = (j.app && j.app.name) + ' · fw ' + j.fw_build + ' · ' + j.board + ' (' + j.chip + ')' +
      ' · built ' + j.build_date + ' · api ' + j.api;
    if ($('fwver').textContent !== line) $('fwver').textContent = line;
    kv($('fw'), [['Version', j.fw_build], ['Variant', j.fw_variant], ['Build date', j.build_date], ['App', j.app && j.app.name],
      ['Board', j.board], ['Chip', j.chip], ['UID', j.uid], ['API version', j.api], ['USB layout', j.usb_layout]]);
    kv($('net'), [['State', NET[j.net_state] || j.net_state], ['USB mounted', yn(j.mounted)],
      ['Device address', j.ip], ['This PC (leased)', j.host_ip], ['Names', j.hostname + '.local, ' + u.boot.alias],
      ['Uptime', j.uptime_s + ' s']]);
    kv($('reach'), [['Loaded from', location.protocol + '//' + location.host + '/'], ['Naming method', u.method],
      ['Proxy check', u.proxyState, /^pass/.test(u.proxyState) ? 'pass' : 'fail'],
      ['Other addresses', u.altUrls.join('  ')]]);
    kv($('counters'), COUNTERS.map(([k, label]) => [label, j[k]]));
    const ul = $('dnsother');
    ul.textContent = '';
    (j.dns_other_last || []).forEach((n) => ul.appendChild(el('li', n)));
    if (!ul.childNodes.length) ul.appendChild(el('li', '(none yet)', 'hint'));
    if (j.bb_slots !== bbShown) {               // flight-recorder slot links
      bbShown = j.bb_slots;
      const b = $('bb');
      b.textContent = '';
      for (let i = 0; i < (j.bb_slots || 0); i++) {
        const a = el('a', i === 0 ? 'This boot' : i === 1 ? '1 boot ago' : i + ' boots ago', 'btn ghost small');
        a.href = '/api/bb' + i + '.txt';
        a.download = u.boot.host + '-bb' + i + '.txt';
        b.appendChild(a);
      }
    }
  });
  $('logdl').download = u.boot.host + '-log.txt';

  // ---- firmware slots and update (GET /api/fw, POST /api/fw/update) ----
  const LAST = {updated: 'updated', reverted: 'went back (reverted)', failed: 'failed', trial: 'on trial',
    forwarding: 'finishing', bought: 'bought, finishing'};
  const OTHER = {empty: 'empty', trial: 'holds an image on trial', bought: 'holds a permanent image'};
  let fw = null, flow = null, file = null;

  function lastText(l) {
    let t = (LAST[l.state] || l.state) + ': ' + l.old_app + ' ' + l.old_version + ' → ' + l.app + ' ' + l.version +
      ' (slot ' + l.from + ' → ' + l.to + ')';
    if (l.why) t += ': ' + l.why;
    return t;
  }

  function showFw() {
    if (!fw) return;
    if (!fw.supported) {
      kv($('fwslots'), [['Firmware update', 'not available on this board yet']]);
      $('fwupd').hidden = true;
      return;
    }
    $('fwupd').hidden = false;
    const l = fw.last;
    kv($('fwslots'), [
      ['Running from slot', fw.slot + (fw.trial ? ' (on trial, ' + fw.trial_left_s + ' s left)' : ''), fw.trial ? 'fail' : ''],
      ['Other slot', OTHER[fw.other] || fw.other],
      ['Last update', l ? lastText(l) : 'none since the last install by UF2',
        l ? (l.state === 'updated' ? 'pass' : /reverted|failed/.test(l.state) ? 'fail' : '') : '']]);
    $('fwinstall').disabled = !!flow || !file || !file.ok;
    $('fwfile').disabled = !!flow;
  }

  async function pollFw() {
    setTimeout(pollFw, flow ? 1000 : 3000);
    try {
      fw = await (await fetch('/api/fw', {cache: 'no-store'})).json();
    } catch (e) { fw = null; }
    showFw();
    if (flow) flowStep();
  }

  /* git describe: 1.2.3, 1.2.3-4-gabc1234, 0.0.0-gabc1234 (before the first tag), each maybe -dirty */
  function vkey(v) {
    const m = /^(\d+)\.(\d+)\.(\d+)(?:-(\d+)-g[0-9a-f]+|-g[0-9a-f]+)?(?:-dirty)?$/.exec(v);
    return m ? [+m[1], +m[2], +m[3], +(m[4] || 0)] : null;
  }
  function relation(app, ver) {
    if (app !== fw.app) return 'other app: ' + app + ' replaces ' + fw.app;
    if (ver === fw.version) return 'same version';
    const a = vkey(ver), b = vkey(fw.version);
    if (a && b) {
      for (let i = 0; i < 4; i++) if (a[i] !== b[i]) return a[i] > b[i] ? 'newer' : 'older';
    }
    return 'a different build (order unknown)';
  }

  /* the .fw header (core/app/fw_header.h): shown before anything is sent; the device checks it again */
  async function readHeader(f) {
    const b = new Uint8Array(await f.slice(0, 512).arrayBuffer());
    const d = new DataView(b.buffer);
    const txt = (o, n) => { let s = ''; for (let i = o; i < o + n && b[i]; i++) s += String.fromCharCode(b[i]); return s; };
    if (b.length < 512 || txt(0, 8) !== 'USBNICFW') return {ok: false, why: 'not a usbnic .fw file'};
    const h = {chip: txt(24, 16), board: txt(40, 32), app: txt(72, 32), version: txt(104, 48), date: txt(152, 24),
      format: d.getUint32(8, true), size: d.getUint32(16, true), boot_kb: d.getUint32(176, true), slot_kb: d.getUint32(180, true)};
    h.ok = true;
    if (h.format !== 1) Object.assign(h, {ok: false, why: '.fw format ' + h.format + ' is not supported'});
    else if (h.size !== f.size) Object.assign(h, {ok: false, why: 'file size differs from its header (damaged?)'});
    else if (h.chip !== fw.chip || h.board !== fw.board)
      Object.assign(h, {ok: false, why: 'made for ' + h.board + ' (' + h.chip + '), this is ' + fw.board + ' (' + fw.chip + ')'});
    else if (h.boot_kb !== fw.boot_kb || h.slot_kb !== fw.slot_kb)
      Object.assign(h, {ok: false, why: 'made for another flash layout'});
    return h;
  }

  $('fwfile').addEventListener('change', async () => {
    const f = $('fwfile').files[0];
    file = null;
    $('fwfileinfo').textContent = '';
    showFw();
    if (!f || !fw) return;
    const h = await readHeader(f);
    file = Object.assign(h, {f});
    const rows = [];
    if (h.app !== undefined) {
      rows.push(['File', h.app + ' ' + h.version + ', built ' + h.date]);
      rows.push(['For', h.board + ' (' + h.chip + '), ' + Math.round(f.size / 1024) + ' KB']);
      rows.push(['Running now', fw.app + ' ' + fw.version + ', built ' + fw.date]);
      if (h.ok) rows.push(['Compared', relation(h.app, h.version), relation(h.app, h.version) === 'newer' ? 'pass' : '']);
    }
    if (!h.ok) rows.push(['Cannot install', h.why, 'fail']);
    kv($('fwfileinfo'), rows);
    showFw();
  });

  function progress(pct, text, cls) {
    $('fwprog').hidden = false;
    if (pct === null) $('fwbar').removeAttribute('value'); else $('fwbar').value = pct;
    $('fwstep').textContent = text;
    $('fwstep').className = 'hint' + (cls ? ' ' + cls : '');
  }

  function finish(text, cls, appChanged) {
    flow = null;
    progress(100, text, cls);
    const a = $('fwafter');
    a.textContent = '';
    if (appChanged) {
      /* the header, the names and the app's page belong to the old app: reload */
      const b = el('button', 'Reload now', 'btn small');
      const note = el('span', '', 'hint');
      b.addEventListener('click', () => location.reload());
      a.appendChild(b);
      a.appendChild(note);
      let n = 5;
      const tick = () => {
        note.textContent = 'The app changed: this page reloads in ' + n + ' s.';
        if (n-- <= 0) location.reload(); else setTimeout(tick, 1000);
      };
      tick();
    }
    showFw();
  }

  /* after the upload: the device restarts, runs the new image on trial, and
   * this page's own requests (this poll, /api/info) are what confirm it */
  function flowStep() {
    if (!flow.t0) return;                       /* still sending */
    const s = Math.round((Date.now() - flow.t0) / 1000);
    const l = fw && fw.last;
    if (l && l.seq > flow.seq0 && /^(updated|reverted|failed)$/.test(l.state)) {
      if (l.state === 'updated') {
        /* the chosen file is what runs now: start over */
        $('fwfile').value = '';
        file = null;
        $('fwfileinfo').textContent = '';
        finish('Updated: ' + l.app + ' ' + l.version + ' runs from slot ' + fw.slot + '.', 'ok', l.app !== flow.app0);
      } else {
        finish((l.state === 'failed' ? 'Update failed: ' : 'The device went back to ' + l.old_app + ' ' + l.old_version +
          ': ') + l.why + '.', 'bad');
      }
      return;
    }
    if (fw && fw.trial) {
      progress(null, 'Running ' + fw.app + ' ' + fw.version + ' on trial in slot ' + fw.slot + ', ' + fw.trial_left_s +
        ' s left: confirming…');
      return;
    }
    if (s > flow.window + 90) {
      finish('No answer from the device for ' + s + ' s. It goes back to the old firmware when nothing reaches it within ' +
        flow.window + ' s of its restart. Reload this page once it is back to see the result.', 'bad');
      return;
    }
    let t = 'Restarting into the new firmware… ' + s + ' s';
    if (s >= 15) t += '. When the new firmware changes the USB device (another app), Windows sets it up again, which ' +
      'can take about 30 s; this page keeps waiting.';
    progress(null, t);
  }

  function upload(f) {
    return new Promise((resolve) => {
      const x = new XMLHttpRequest();
      x.open('POST', '/api/fw/update');
      x.setRequestHeader(u.boot.token_header, u.boot.token);
      x.setRequestHeader('Content-Type', 'application/octet-stream');
      x.upload.onprogress = (e) => {
        if (e.lengthComputable) progress(Math.round(95 * e.loaded / e.total), 'Sending and writing… ' +
          Math.round(100 * e.loaded / e.total) + ' %');
      };
      x.upload.onload = () => progress(97, 'Checking the written image…');
      x.onload = () => {
        let j = {};
        try { j = JSON.parse(x.responseText); } catch (e) { /* not JSON */ }
        resolve({status: x.status, j});
      };
      x.onerror = () => resolve({status: 0, j: {}});
      x.send(f);
    });
  }

  $('fwinstall').addEventListener('click', async () => {
    if (!file || !file.ok || flow) return;
    try { fw = await (await fetch('/api/fw', {cache: 'no-store'})).json(); } catch (e) { /* below */ }
    if (!fw) { u.toast('The device does not answer.', 'err'); return; }
    if (fw.blocked) { u.toast('Not now: ' + fw.blocked, 'err'); return; }
    const rel = relation(file.app, file.version);
    if (!confirm('Install ' + file.app + ' ' + file.version + ' (' + rel + ')?\n\n' +
      'The app stops now. The device writes the file into slot ' + (fw.slot === 'A' ? 'B' : 'A') + ' and restarts into it ' +
      'on trial. Keep this page open: if this PC does not reach the device within ' + fw.window_s + ' s of the restart, ' +
      'it goes back to ' + fw.app + ' ' + fw.version + '.')) return;
    flow = {t0: 0, seq0: fw.last ? fw.last.seq : 0, window: fw.window_s, app0: fw.app};
    $('fwafter').textContent = '';
    showFw();
    progress(0, 'Sending…');
    const r = await upload(file.f);
    if (r.status === 200) {
      flow.t0 = Date.now();
      progress(null, 'Written and checked. Restarting into slot ' + r.j.slot + '…');
      return;
    }
    if (r.status === 0) {
      /* no answer: refused early (the connection closed while sending) or the link went down */
      let why = 'the connection closed during the upload';
      try {
        const f2 = await (await fetch('/api/fw', {cache: 'no-store'})).json();
        if (f2.blocked) why = f2.blocked;
        else if (f2.updating) { flow.t0 = Date.now(); progress(null, 'The device is restarting…'); return; }
      } catch (e) { flow.t0 = Date.now(); progress(null, 'The device does not answer; waiting…'); return; }
      finish('Not installed: ' + why + '.', 'bad');
      return;
    }
    if (r.status >= 500 && r.j.rebooting) {
      flow.t0 = Date.now();
      finish('Update failed: ' + (r.j.why || r.status) + '. The device restarts into ' + fw.app + ' ' + fw.version +
        ', which is unchanged.', 'bad');
      return;
    }
    finish('Not installed: ' + (r.j.why || 'refused (' + r.status + ')') + '. Nothing was changed.', 'bad');
  });
  pollFw();

  // ---- log ----
  async function pollLog() {
    setTimeout(pollLog, 2000);
    if (!$('logfollow').checked || document.hidden) return;
    try {
      const r = await fetch('/api/log', {cache: 'no-store'});
      const pre = $('log');
      const atBottom = pre.scrollTop + pre.clientHeight >= pre.scrollHeight - 4;
      pre.textContent = await r.text();
      if (atBottom) pre.scrollTop = pre.scrollHeight;
    } catch (e) { /* the header shows the link */ }
  }
  pollLog();

  // ---- bootloader ----
  $('bootsel').addEventListener('click', async () => {
    if (!confirm('Reboot the device into its USB bootloader? The network goes away until it is flashed or replugged.')) return;
    try {
      const r = await u.api('/api/bootsel', {method: 'POST'});
      if (r.ok) { $('bootsel').disabled = true; u.toast('Rebooting into the bootloader.'); }
      else u.toast('Reboot refused: ' + ((await r.json().catch(() => ({}))).why || r.status), 'err');
    } catch (e) { u.toast('Reboot failed: ' + e.message, 'err'); }
  });

  // ---- CSRF self-test (T10). The result is also kept in this browser for probe's results JSON. ----
  const CHECKS = ['same_origin_token', 'no_token', 'wrong_token', 'cross_origin_simple', 'cross_origin_preflight'];
  async function rejects() { const r = await fetch('/api/info', {cache: 'no-store'}); return (await r.json()).csrf_reject; }
  async function post(url, opts) {
    try {
      const r = await fetch(url, Object.assign({method: 'POST', body: 'x', cache: 'no-store'}, opts));
      return {status: r.status, type: r.type};
    } catch (e) { return {error: e.name + ': ' + e.message}; }
  }
  $('csrf_run').addEventListener('click', async () => {
    const res = {};
    $('csrf_run').disabled = true;
    const rows = [];
    const other = /^\d+\.\d+\.\d+\.\d+(:\d+)?$/.test(location.host) ? 'http://' + u.boot.alias : 'http://' + u.boot.ip;
    const T = {[u.boot.token_header]: u.boot.token};
    let r, before, after, ok;
    try {
      r = await post('/api/csrf-check', {headers: T});
      ok = r.status === 200; rows.push(['1. same origin + token', JSON.stringify(r) + ' (expect 200)', ok ? 'pass' : 'fail']);
      res.same_origin_token = {r, ok};

      before = await rejects();
      r = await post('/api/csrf-check', {});
      after = await rejects();
      ok = r.status === 403 && after === before + 1; rows.push(['2. same origin, no token', JSON.stringify(r) + ' (expect 403)', ok ? 'pass' : 'fail']);
      res.no_token = {r, ok};

      r = await post('/api/csrf-check', {headers: {[u.boot.token_header]: 'deadbeef'}});
      ok = r.status === 403; rows.push(['3. same origin, wrong token', JSON.stringify(r) + ' (expect 403)', ok ? 'pass' : 'fail']);
      res.wrong_token = {r, ok};

      before = await rejects();
      r = await post(other + '/api/csrf-check', {mode: 'no-cors'});
      after = await rejects();
      ok = r.type === 'opaque' ? after === before + 1 : !!r.error;
      rows.push(['4. cross origin (' + other + '), simple POST', JSON.stringify(r) + ', device rejects +' + (after - before) +
        ' (expect 403 on the device, or blocked)', ok ? 'pass' : 'fail']);
      res.cross_origin_simple = {target: other, r, device_rejects: after - before, ok};

      before = await rejects();
      r = await post(other + '/api/csrf-check', {mode: 'cors', headers: T});
      after = await rejects();
      ok = !!r.error && after === before;       /* preflight must fail, the POST never reaches the device */
      rows.push(['5. cross origin + token header (needs preflight)', JSON.stringify(r) + ', device saw ' + (after - before) +
        ' (expect network error, 0)', ok ? 'pass' : 'fail']);
      res.cross_origin_preflight = {target: other, r, ok};
    } catch (e) {
      rows.push(['error', e.message, 'fail']);
    }
    res.pass = CHECKS.every((k) => res[k] && res[k].ok);
    rows.push(['T10', res.pass ? 'PASS' : 'FAIL', res.pass ? 'pass' : 'fail']);
    kv($('csrf_res'), rows);
    u.store.set('csrf', {nonce: u.boot.nonce, at: new Date().toISOString(), results: res});
    $('csrf_run').disabled = false;
  });

  u.actionsList($('actions'));
})();
