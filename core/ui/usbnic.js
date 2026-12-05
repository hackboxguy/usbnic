// SPDX-License-Identifier: Apache-2.0
// usbnic shared page shell (core/ui), served as /usbnic.js to every app.
//
//   const u = await usbnic.start({title: 'My app', rows: [['app.x', 'X']]});
//
// start() loads /api/session (token, names), then fills whatever of these
// elements the page has:
//   header                    gets #fwver: app, firmware version, board, build date
//   #badge                    live / offline
//   #loc #method #proxy #alts how the page was reached, proxy check
//   #info                     device table (core rows + the app's rows)
//   #log #logfollow           device log
//   #actions                  registered actions, the running job, cancel
//   #bootsel                  "reboot to bootloader" button
// u.api(path, opts) is fetch() with the per-boot token on POSTs.
// u.onInfo(fn) is called with every /api/info result.
// No external URLs: everything comes from the device.
'use strict';
window.usbnic = (() => {
  const $ = (id) => document.getElementById(id);
  function el(tag, text, cls) {
    const e = document.createElement(tag);
    if (text !== undefined) e.textContent = text;
    if (cls) e.className = cls;
    return e;
  }
  function showRows(tableId, rows) {
    const t = $(tableId);
    t.textContent = '';
    rows.forEach(([k, v, cls]) => {
      const tr = el('tr');
      tr.appendChild(el('th', k));
      tr.appendChild(el('td', v, cls));
      t.appendChild(tr);
    });
  }
  const get = (obj, path) => path.split('.').reduce((o, p) => (o == null ? o : o[p]), obj);

  const CORE_ROWS = [
    ['fw_variant', 'Variant'], ['fw_build', 'Build'], ['app.name', 'App'], ['board', 'Board'], ['chip', 'Chip'],
    ['uid', 'UID'], ['hostname', 'Hostname'], ['ip', 'Device IP'], ['host_ip', 'Host IP (DHCP)'],
    ['uptime_s', 'Uptime (s)'], ['reset_reason', 'Reset reason'], ['net_state', 'Network state'],
    ['mounted', 'USB mounted'], ['usb_config', 'USB configuration'], ['usb_mounts', 'USB mounts'],
    ['ncm_req_ok', 'NCM requests answered'], ['ncm_req_stall', 'NCM requests stalled'],
    ['dhcp_leases', 'DHCP leases'], ['dns_q_total', 'DNS queries'],
    ['dns_q_own', 'DNS own name'], ['dns_q_other', 'DNS other names'],
    ['mdns_rx', 'mDNS packets rx'], ['ipv6_drops', 'IPv6 frames dropped'],
    ['http_reqs', 'HTTP requests'], ['http_conns', 'HTTP connections'], ['http_stalled', 'HTTP stalled (closed)'],
    ['rx_pkts', 'RX frames'], ['tx_pkts', 'TX frames'],
    ['tx_drops', 'TX drops'], ['txq_max', 'TX queue peak'], ['pbuf_fail', 'pbuf alloc fails'],
    ['lwip_mem_used', 'lwIP heap used'], ['lwip_mem_max', 'lwIP heap peak'],
    ['ncm_profile', 'NCM profile'], ['csrf_ok', 'CSRF accepted'], ['csrf_reject', 'CSRF rejected']];

  const u = {$, el, showRows, boot: null, info: null, proxyState: 'pending', method: 'other'};
  const infoHooks = [];
  u.onInfo = (fn) => infoHooks.push(fn);

  u.api = (path, opts = {}) => {
    const o = Object.assign({cache: 'no-store'}, opts);
    if ((o.method || 'GET') !== 'GET') o.headers = Object.assign({[u.boot.token_header]: u.boot.token}, o.headers || {});
    return fetch(path, o);
  };

  function setBadge(ok, text) {
    const b = $('badge');
    if (!b) return;
    b.textContent = text;
    b.className = 'badge ' + (ok ? 'ok' : 'bad');
  }

  // ---- how was the page reached ----
  function reach() {
    const host = location.host;
    if (/^\d+\.\d+\.\d+\.\d+(:\d+)?$/.test(host)) u.method = 'raw IP';
    else if (/\.local$/i.test(location.hostname)) u.method = 'mDNS (.local)';
    else if (/\.usb$/i.test(location.hostname)) u.method = 'device DNS (.usb)';
    if ($('loc')) $('loc').textContent = location.protocol + '//' + host + '/';
    if ($('method')) $('method').textContent = u.method;
    const alts = $('alts');
    if (alts) {
      ['http://' + u.boot.ip + '/', 'http://' + u.boot.host + '.local/',
       'http://' + u.boot.host + '.usb/', 'http://' + u.boot.alias + '/'].forEach((x) => {
        const a = el('a', x); a.href = x; alts.appendChild(a); alts.appendChild(document.createTextNode(' '));
      });
    }
  }

  // ---- /api/info ----
  let rows = CORE_ROWS;
  function renderInfo(j) {
    const t = $('info');
    if (!t) return;
    t.textContent = '';
    rows.forEach(([k, label]) => {
      const tr = el('tr');
      tr.appendChild(el('th', label));
      tr.appendChild(el('td', String(get(j, k))));
      t.appendChild(tr);
    });
  }

  async function poll() {
    try {
      const r = await fetch('/api/info', {cache: 'no-store'});
      const txt = await r.text();
      let j;
      try { j = JSON.parse(txt); } catch (e) {
        u.proxyState = 'FAIL: /api/info is not JSON (proxy or block page?) status ' + r.status;
        if ($('proxy')) $('proxy').textContent = u.proxyState;
        setBadge(false, 'unexpected response');
        return;
      }
      /* The device reports the address it saw this browser at. Through a
       * proxy it would see the proxy, not the address it leased. */
      if (j.nonce !== u.boot.nonce) {
        u.proxyState = 'MISMATCH: session ' + u.boot.nonce + ' vs api ' + j.nonce +
          ' (proxy, or the device rebooted: reload)';
      } else if (u.boot.seen_from !== j.host_ip) {
        u.proxyState = 'MISMATCH: device saw this browser at ' + u.boot.seen_from +
          ', leased ' + j.host_ip + ' (proxy in the path?)';
      } else {
        u.proxyState = 'pass (nonce ' + j.nonce + ', seen from ' + u.boot.seen_from + ')';
      }
      if ($('proxy')) $('proxy').textContent = u.proxyState;
      u.info = j;
      renderInfo(j);
      renderVersion(j);
      setBadge(true, 'live · up ' + j.uptime_s + ' s');
      infoHooks.forEach((fn) => fn(j));
    } catch (e) {
      setBadge(false, 'offline: ' + e.message);
    }
  }

  /* firmware identity, visible on every app's page */
  function renderVersion(j) {
    let v = $('fwver');
    if (!v) {
      const h = document.querySelector('header');
      if (!h) return;
      v = el('span', '', 'fwver'); v.id = 'fwver';
      h.appendChild(v);
    }
    const t = (j.app && j.app.name) + ' · fw ' + j.fw_build + ' · ' + j.board + ' (' + j.chip + ')' +
      ' · built ' + j.build_date + ' · api ' + j.api;
    if (v.textContent !== t) v.textContent = t;
  }

  async function pollLog() {
    const f = $('logfollow');
    if (!$('log') || (f && !f.checked)) return;
    try {
      const r = await fetch('/api/log', {cache: 'no-store'});
      const pre = $('log');
      const atBottom = pre.scrollTop + pre.clientHeight >= pre.scrollHeight - 4;
      pre.textContent = await r.text();
      if (atBottom) pre.scrollTop = pre.scrollHeight;
    } catch (e) { /* shown by the badge */ }
  }

  // ---- actions and the job ----
  let jobTimer = null;
  function renderJob(j) {
    const box = $('job');
    if (!box) return;
    box.textContent = '';
    if (!j || j.state === 'idle') { box.appendChild(el('span', 'no job yet', 'hint')); return; }
    const line = el('div');
    line.appendChild(el('span', 'Job ' + j.job + ' ' + j.action + ': '));
    if (j.state === 'running') {
      const p = el('progress'); p.max = 100; p.value = j.percent;
      line.appendChild(p);
      line.appendChild(el('span', ' ' + j.percent + ' % ' + j.step +
        (j.size ? ' (' + j.bytes + ' of ' + j.size + ' bytes)' : '')));
      const c = el('button', 'Cancel', 'secondary');
      c.addEventListener('click', () => u.api('/api/job/cancel', {method: 'POST'}).then(pollJob));
      line.appendChild(document.createTextNode(' '));
      line.appendChild(c);
    } else {
      line.appendChild(el('span', (j.pass ? 'PASS' : 'FAIL') + (j.message ? ': ' + j.message : ''), j.pass ? 'pass' : 'fail'));
    }
    box.appendChild(line);
  }

  async function pollJob() {
    try {
      const j = await (await fetch('/api/job', {cache: 'no-store'})).json();
      renderJob(j);
      clearTimeout(jobTimer);
      jobTimer = setTimeout(pollJob, j.state === 'running' ? 250 : 2000);
      return j;
    } catch (e) {
      clearTimeout(jobTimer);
      jobTimer = setTimeout(pollJob, 2000);
      return null;
    }
  }

  /* start an action: params = form-encoded string; file = File/Blob for a source action */
  u.startAction = async (id, params, file) => {
    const path = '/api/action/' + encodeURIComponent(id) + (file && params ? '?' + params : '');
    const opts = {method: 'POST'};
    if (file) { opts.body = file; opts.headers = {'Content-Type': 'application/octet-stream'}; }
    else if (params) { opts.body = params; opts.headers = {'Content-Type': 'application/x-www-form-urlencoded'}; }
    clearTimeout(jobTimer);
    jobTimer = setTimeout(pollJob, 250);           /* show progress while a source uploads */
    const r = await u.api(path, opts);
    const j = await r.json().catch(() => ({ok: false, why: 'status ' + r.status}));
    pollJob();
    return Object.assign({status: r.status}, j);
  };

  async function actions() {
    const box = $('actions');
    if (!box) return;
    let list;
    try { list = await (await fetch('/api/actions', {cache: 'no-store'})).json(); } catch (e) { return; }
    box.textContent = '';
    box.classList.add('actions');
    if (!list.actions.length) box.appendChild(el('p', 'This app has no actions.', 'hint'));
    list.actions.forEach((a) => {
      const row = el('div', undefined, 'act');
      row.appendChild(el('span', a.title, 'title'));
      const params = el('input'); params.type = 'text'; params.placeholder = 'parameters, e.g. a=1&b=2';
      row.appendChild(params);
      let file = null;
      if (a.flags.includes('needs_source')) { file = el('input'); file.type = 'file'; row.appendChild(file); }
      const go = el('button', 'Start');
      const msg = el('span', '', 'hint');
      go.addEventListener('click', async () => {
        if (file && !file.files.length) { msg.textContent = 'choose a file first'; return; }
        if (a.flags.includes('writes_target') && !confirm(a.title + ': this changes the attached target. Continue?')) return;
        msg.textContent = '';
        const r = await u.startAction(a.id, params.value.trim(), file ? file.files[0] : null);
        if (!r.ok) msg.textContent = 'refused: ' + r.status + ' ' + (r.why || '') + (r.job ? ' (job ' + r.job + ' running)' : '');
      });
      row.appendChild(go);
      if (a.flags.includes('writes_target')) row.appendChild(el('span', 'writes target', 'warn'));
      row.appendChild(msg);
      row.appendChild(el('code', a.id, 'hint'));
      box.appendChild(row);
    });
    const job = el('div', undefined, 'job'); job.id = 'job';
    box.appendChild(job);
    renderJob(list.job);
    pollJob();
  }

  function bootsel() {
    const b = $('bootsel');
    if (!b) return;
    b.addEventListener('click', async () => {
      if (!confirm('Reboot the device into its USB bootloader? The network goes away until it is flashed or replugged.')) return;
      const r = await u.api('/api/bootsel', {method: 'POST'});
      b.textContent = r.ok ? 'rebooting into the bootloader…' : 'refused (' + r.status + ')';
    });
  }

  u.start = async ({title, rows: appRows = []} = {}) => {
    try {
      u.boot = await (await fetch('/api/session', {cache: 'no-store'})).json();
    } catch (e) {
      setBadge(false, 'offline: /api/session ' + e.message);
      throw e;
    }
    if (u.boot.api !== 1) setBadge(false, 'unsupported API version ' + u.boot.api);
    document.title = (title || u.boot.app) + ' ' + u.boot.host;
    rows = CORE_ROWS.concat(appRows);
    reach();
    bootsel();
    actions();
    poll(); pollLog();
    setInterval(poll, 1000);
    setInterval(pollLog, 2000);
    return u;
  };
  return u;
})();
