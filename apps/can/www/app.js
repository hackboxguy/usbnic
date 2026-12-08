// SPDX-License-Identifier: Apache-2.0
// can page: the bus state (what the device reports), open/close under the
// ownership rules (slcan wins), the slcan service switch, counters, and the
// live view (channel can.frames through /usbnic-ws.js, decoded and kept by
// /canview.js): one row per ID and direction, and a trace of the last 5000
// frames. Bus data only ever reaches the page as text (textContent).
'use strict';
(async function () {
  const u = await usbnic.start();
  const {$, el} = u;
  const C = usbnicCan;
  const SL = {normal: 'sends, receives and acknowledges frames on the bus',
    'listen-only': 'receives every frame; never sends, not even an acknowledgement',
    loopback: 'internal self-test: frames sent come back as received; nothing reaches the bus'};
  const MODEHINT = {listen: SL['listen-only'] + '.', normal: SL.normal + '. Only at the bus\'s own bit rate.',
    loopback: SL.loopback + '.'};
  const showModeHint = () => { $('c_modehint').textContent = MODEHINT[$('c_mode').value]; };
  $('c_mode').addEventListener('change', showModeHint);
  showModeHint();

  async function run(id, params) {
    const r = await u.startAction(id, params);
    if (!r.ok) u.toast(u.why(r), 'err');           // e.g. 409 with the device's reason, as it comes
  }
  $('c_open').addEventListener('click', () => run('can.bus',
    new URLSearchParams({mode: $('c_mode').value, bitrate: $('c_rate').value}).toString()));
  $('c_close').addEventListener('click', () => run('can.bus', 'mode=closed'));
  $('c_slcan').addEventListener('click', () =>
    run('can.slcan', 'on=' + ($('c_slcan').getAttribute('aria-checked') === 'true' ? '0' : '1')));
  $('c_sloff').addEventListener('click', () => run('can.slcan', 'on=0'));

  // ---- the live view ----
  const view = new C.View();
  const page = {view, draws: 0, paused: null, sub: null};
  window.canPage = page;                    // for scripts and the browser test (hosttest)
  let dirty = false, timer = 0, lastDraw = 0, tab = 'ids', streamState = 'idle', lastBus = null;

  const live = usbnic.stream(u, {status: $('c_live'), onState: (st, detail) => {
    streamState = st;
    showStale(detail);
  }});
  page.stream = live;
  live.channel('can.frames', (data) => {
    view.message(data);
    poke();
  }, (ok, why) => {
    page.sub = ok;
    if (!ok) u.toast('live view: ' + (why || 'not available'), 'err');
  });

  function showStale(detail) {
    const stale = streamState !== 'open';
    $('c_view').classList.toggle('stale', stale && view.frames > 0);
    $('c_stale').hidden = !stale || view.frames === 0;
    $('c_stale').textContent = 'Not live (' + (detail || streamState) + '): what is shown is the last ' +
      'picture, kept until the stream is back.';
  }

  // redraw at most 10 times a second, however fast frames come
  function poke() {
    dirty = true;
    if (!timer) timer = setTimeout(draw, Math.max(0, 100 - (performance.now() - lastDraw)));
  }
  function draw() {
    timer = 0;
    if (!dirty) return;
    dirty = false;
    lastDraw = performance.now();
    page.draws++;
    drawLosses();
    if (tab === 'ids') drawIds(); else drawTrace();
  }

  // losses: always shown, with what they mean
  function drawLosses() {
    const s = view.status || {};
    const vd = s.view_drops || 0, ed = s.echo_drops || 0;
    u.kv($('c_loss'), [
      ['frames on this page', view.frames + (view.bad ? ' (' + view.bad + ' messages not understood)' : '')],
      ['lost in the view (since the device started)', vd, vd ? 'warn' : ''],
      ['sent frames not shown (receive ring busy)', ed, ed ? 'warn' : ''],
      ['batches marked with losses (on this page)', view.flaggedView + view.flaggedEcho,
        view.flaggedView + view.flaggedEcho ? 'warn' : ''],
    ]);
    $('c_losshint').textContent = vd || ed || view.flaggedView || view.flaggedEcho
      ? 'Losses here are in this view only: when the connection to this page does not keep up, the view ' +
        'drops frames rather than hold anything back. slcan and the bus are not affected.'
      : 'Nothing lost in the view. If the connection to this page cannot keep up, the view drops frames ' +
        'and says so here; slcan and the bus are never affected.';
  }

  // by ID: rows kept and updated in place
  const rowEls = new Map();                 // key -> {tr, cells}
  function drawIds() {
    const tb = $('c_ids').tBodies[0];
    if (view.table.added) {
      view.table.added = false;
      if (view.table.rows.size === 0) { tb.textContent = ''; rowEls.clear(); }
      for (const r of view.table.sorted()) {
        let e = rowEls.get(r.key);
        if (!e) {
          const tr = el('tr', null, r.tx ? 'tx' : '');
          const cells = ['', '', 'num', 'num', 'num', 'num', '', 'num'].map((c) => tr.appendChild(el('td', '', c)));
          cells[0].textContent = C.fmtId(r.id, r.ext);
          cells[1].textContent = r.tx ? 'TX' : 'RX';
          e = {tr, cells};
          rowEls.set(r.key, e);
        }
        tb.appendChild(e.tr);               // in sorted order
      }
    }
    for (const r of view.table.rows.values()) {
      if (!r.dirty) continue;
      r.dirty = false;
      const c = rowEls.get(r.key).cells;
      c[2].textContent = r.count;
      c[3].textContent = C.fmtPeriod(r.period);
      c[4].textContent = C.fmtRate(r.period);
      c[5].textContent = r.dlc;
      c[6].textContent = C.fmtData(r.data, 0, r.dlc, r.rtr);
      c[7].textContent = C.fmtTime(r.last);
    }
    const n = view.table.rows.size;
    $('c_idsinfo').textContent = n + ' ID' + (n === 1 ? '' : 's') + ' (each direction its own row)' +
      (view.table.other ? '; ' + view.table.other + ' frames of further IDs counted without a row (at most ' +
        view.table.max + ' rows)' : '') + '. Period: smoothed over the last frames of that ID.';
  }

  // trace: live, the newest LIVE_LINES; paused, everything kept at the pause
  const LIVE_LINES = 200;
  let filter = {match: null}, dir = 'all', traceVer = 0;   // traceVer: pause, Clear, filter changed
  function matcher() {
    const m = filter.match;
    if (!m && dir === 'all') return null;
    return (id, fl) => (dir === 'all' || (dir === 'tx') === !!(fl & C.F_TX)) && (!m || m(id));
  }
  let traceKey = null, shown = 0;            // what the paused text was built from
  function drawTrace() {
    const tr = page.paused ? page.paused.trace : view.trace;
    const key = page.paused ? traceVer : null;
    if (!key || key !== traceKey) {       // paused: rebuilt only when the pause, filter or Clear changed it
      traceKey = key;
      const lines = tr.newest(page.paused ? tr.n : LIVE_LINES, matcher()).map((i) => tr.line(i));
      shown = lines.length;
      $('c_trace').textContent = lines.length ? lines.join('\n') : 'no frames' + (filter.match || dir !== 'all'
        ? ' that match the filter' : '');
    }
    const lines = {length: shown};
    const kept = tr.size();
    $('c_trinfo').textContent = page.paused
      ? 'Paused: the ' + kept + ' frames kept at the pause, newest first (' + lines.length + ' match). Since the ' +
        'pause ' + (view.frames - page.paused.frames) + ' more frames came; they are counted and kept ' +
        '(the newest ' + C.TRACE_MAX + '), not shown until you resume.'
      : 'Live: the newest ' + Math.min(LIVE_LINES, lines.length) + ' of the ' + kept + ' frames kept (the last ' +
        C.TRACE_MAX + '), newest first. Pause to see them all.';
  }
  $('c_pause').addEventListener('click', () => {
    page.paused = page.paused ? null : {trace: view.trace.copy(), frames: view.frames};
    traceVer++;
    $('c_pause').textContent = page.paused ? 'Resume' : 'Pause';
    poke();
  });
  $('c_clear').addEventListener('click', () => {
    view.trace.clear();
    if (page.paused) page.paused = {trace: view.trace.copy(), frames: view.frames};
    traceVer++;
    poke();
  });
  $('c_reset').addEventListener('click', () => { view.table.clear(); poke(); });
  $('c_filter').addEventListener('input', () => {
    const f = C.parseFilter($('c_filter').value);
    $('c_filter').classList.toggle('invalid', !!f.why);
    $('c_filter').title = f.why || '';
    if (!f.why) { filter = f; traceVer++; poke(); }
  });
  $('c_dir').addEventListener('change', () => { dir = $('c_dir').value; traceVer++; poke(); });
  function showTab(t) {
    tab = t;
    $('c_pane_ids').hidden = t !== 'ids';
    $('c_pane_trace').hidden = t !== 'trace';
    $('c_tab_ids').setAttribute('aria-selected', String(t === 'ids'));
    $('c_tab_trace').setAttribute('aria-selected', String(t === 'trace'));
    $('c_tab_ids').classList.toggle('ghost', t !== 'ids');
    $('c_tab_trace').classList.toggle('ghost', t !== 'trace');
    view.table.added = true;                // redraw all rows
    for (const r of view.table.rows.values()) r.dirty = true;
    poke();
  }
  $('c_tab_ids').addEventListener('click', () => showTab('ids'));
  $('c_tab_trace').addEventListener('click', () => showTab('trace'));
  poke();

  // ---- the bus card, from /api/info ----
  let synced = false;
  u.onInfo((j) => {
    const a = j.app || {};
    if (a.bus === undefined) return;
    const open = a.bus !== 'closed';
    const st = $('c_state');
    st.textContent = open ? 'OPEN · ' + a.bus.toUpperCase() + ' · ' + (a.bitrate / 1000) + ' kbit/s'
      : 'CLOSED';
    st.className = 'mono ' + (!open ? '' : a.bus === 'normal' ? 'warn' : 'ok');
    $('c_statehint').textContent = open
      ? SL[a.bus] + '. Opened from the ' + (a.opened_by === 'slcan' ? 'slcan client' : 'page') + '; ' +
        (a.error_state || '') + ', sample point ' + (a.sample_point_permille / 10) + ' %.'
      : 'Off the bus (the controller is in configuration mode). Last close: ' + a.last_close + '.';
    $('c_ctrl').hidden = a.controller_ok;
    $('c_stall').hidden = !a.tx_stalled;
    $('c_stall').textContent = 'Frames are waiting to be sent and none went out for a second: is another node ' +
      'on the bus at this bit rate to acknowledge them? (TEC ' + a.tec + ')';
    // slcan owns the bus: the page cannot open or close it, and says the way out
    const slOwns = open && a.opened_by === 'slcan';
    $('c_owner').hidden = !slOwns;
    $('c_btns').hidden = slOwns;
    $('c_setup').hidden = slOwns;
    $('c_open').disabled = open;
    $('c_close').disabled = !open;
    $('c_lonote').hidden = a.bus !== 'listen-only';
    if (a.bus !== lastBus) { lastBus = a.bus; showStale(); }
    if (!synced) { synced = true; $('c_rate').value = String(a.bitrate); }
    const sw = $('c_slcan');
    sw.setAttribute('aria-checked', a.slcan_on ? 'true' : 'false');
    $('c_slstate').textContent = !a.slcan_on ? 'off' : a.slcan_connected ? 'on, a client is connected' +
      (a.slcan_timestamps ? ' (timestamps on)' : '') : 'on, no client';
    $('c_port').textContent = a.slcan_port;
    const ip = j.ip || location.hostname;
    $('c_py').textContent = `can.Bus(interface="slcan", channel="socket://${ip}:${a.slcan_port}", ` +
      `bitrate=${a.bitrate}, listen_only=True)`;
    const sn = [10000, 20000, 50000, 100000, 125000, 250000, 500000, 800000, 1000000].indexOf(a.bitrate);
    $('c_linux').textContent = sn < 0 ? 'the bit rate is not one of slcan\'s S0..S8'
      : `socat pty,link=/tmp/cantty,raw tcp:${ip}:${a.slcan_port} & ` +
        `sudo slcand -s${sn} -o /tmp/cantty can0 && sudo ip link set can0 up`;
    u.kv($('c_kv'), [
      ['received', a.rx], ['sent (confirmed by the controller)', a.tx],
      ['loaded into the controller', a.tx_loaded], ['waiting to be sent', a.tx_queued],
      ['lost in the controller', a.overflow_controller, a.overflow_controller ? 'bad' : ''],
      ['lost in the ring (PC too slow)', a.overflow_ring, a.overflow_ring ? 'bad' : ''],
      ['lost on the network', a.overflow_network, a.overflow_network ? 'bad' : ''],
      ['received with no slcan client', a.no_client],
      ['error counters TEC / REC', a.tec + ' / ' + a.rec],
      ['malformed slcan commands (connection closed)', a.malformed],
    ]);
  });
})();
