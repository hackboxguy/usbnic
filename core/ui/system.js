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
      else u.toast('Reboot refused (' + r.status + ')', 'err');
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
