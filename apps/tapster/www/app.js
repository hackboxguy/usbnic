// SPDX-License-Identifier: Apache-2.0
// tapster page: tip switch, width slider, tap / repeat, live status, on the
// shared shell (/usbnic.js). Safety state (the switch, the running train) is
// only ever shown as /api/info and /api/job report it, never assumed.
'use strict';
(async function () {
  const u = await usbnic.start();
  const {$, kv} = u;
  const GAP_MIN = 5;            // ms the period must exceed the width by (device: period > width)
  const GAP_HINT = 20;          // below this a panel may merge or miss touches
  const SHORT = 26;             // below this some panels miss touches
  const r1 = (v) => Math.round(v * 10) / 10;
  const p1 = (v) => String(r1(v));                     // "50" or "50.5": the device's 0.1 ms format
  const saved = u.store.get('tapster', {});

  // ---- controls ----
  const width = u.slider({label: 'Pulse width', min: 20, max: 2000, log: true, value: saved.width || 50,
    round: (v) => (v < 100 ? Math.round(v) : Math.round(v / 5) * 5), number: {min: 0.1, max: 2000, step: 0.1, unit: 'ms'},
    fmt: (v) => p1(v) + ' ms', warnBelow: SHORT, scale: ['20 ms', '2 s']});
  const rate = u.slider({label: 'Rate', min: 0.5, max: 25, log: true, value: saved.rate || 5,
    round: (v) => (v < 10 ? r1(v) : Math.round(v)), fmt: (v) => v + ' touches/s', scale: ['0.5/s', '25/s']});
  const dur = u.slider({label: 'Duration', min: 1, max: 500, log: true, value: saved.dur || 10,
    round: (v) => (v < 60 ? Math.round(v) : Math.round(v / 5) * 5),
    fmt: (v) => (v < 60 ? v + ' s' : Math.floor(v / 60) + ' min' + (v % 60 ? ' ' + (v % 60) + ' s' : '')), scale: ['1 s', '500 s']});
  $('t_width').appendChild(width.root);
  $('t_rep').appendChild(rate.root);
  $('t_rep').appendChild(dur.root);
  $('t_repeat').checked = !!saved.repeat;
  let lowered = false;          // the rate was lowered to fit a wider pulse

  function save() {
    u.store.set('tapster', {width: isFinite(width.value) ? width.value : 50, rate: rate.value, dur: dur.value,
      repeat: $('t_repeat').checked});
  }

  /* the train the controls describe; ok false with a reason if the device would refuse it */
  function plan() {
    const w = width.value, rep = $('t_repeat').checked;
    if (!isFinite(w)) return {ok: false, why: 'Enter a width from 0.1 to 2000 ms (0.1 ms steps).'};
    if (!rep) return {ok: true, w};
    const cap = Math.min(25, Math.floor(1000 / (w + GAP_MIN) * 10) / 10);
    if (cap < 0.5) return {ok: false, cap, w, why: 'Too wide to repeat: at most ' + (2000 - GAP_MIN) + ' ms at 0.5 touches/s.'};
    const period = Math.max(r1(1000 / Math.min(rate.value, cap)), Math.ceil((w + GAP_MIN) * 10) / 10);
    return {ok: true, w, cap, period, gap: r1(period - w), n: Math.max(1, Math.round(dur.value * 1000 / period))};
  }

  function controls() {
    const w = width.value, rep = $('t_repeat').checked;
    $('t_rep').hidden = !rep;
    width.hint.hidden = !(w < SHORT);
    width.hint.textContent = 'Under ' + SHORT + ' ms: some panels miss touches this short.';
    const p = plan();
    if (rep && p.cap !== undefined) {
      rate.setCap(p.cap < 25 ? p.cap : null);
      if (p.cap >= 0.5 && rate.value > p.cap) { rate.set(p.cap); lowered = true; }
      const q = plan();
      rate.hint.hidden = !q.ok;
      if (q.ok) {
        rate.hint.textContent = 'interval ' + q.period + ' ms, gap ' + q.gap + ' ms' +
          (q.gap < GAP_HINT ? ': a short gap, a panel may merge or miss touches' : '') +
          (lowered ? '. Rate lowered to ' + rate.value + '/s to fit the width.' : '');
        rate.hint.className = 'hint' + (q.gap < GAP_HINT || lowered ? ' warn' : '');
        dur.hint.hidden = false;
        dur.hint.textContent = 'about ' + q.n + ' touch' + (q.n === 1 ? '' : 'es') + '; the device ends the run by itself';
      } else dur.hint.hidden = true;
    }
    save();
    render();
  }
  width.onchange = () => controls();
  rate.onchange = () => { lowered = false; controls(); };
  dur.onchange = () => controls();
  $('t_repeat').addEventListener('change', controls);
  $('t_unarmed').addEventListener('change', render);

  // ---- actions ----
  let switchPending = '';       // request sent, job not seen yet
  async function run(id, params) {
    const r = await u.startAction(id, params);
    if (!r.ok) u.toast(u.why(r), 'err');
    return r;
  }
  const isPulseJob = (j) => j && j.state === 'running' && (j.action === 'tapster.tap' || j.action === 'tapster.repeat');
  const isTipJob = (j) => j && j.state === 'running' && (j.action === 'tapster.arm' || j.action === 'tapster.disarm');

  $('t_go').addEventListener('click', async () => {
    if (isPulseJob(u.job)) { u.cancelJob(); return; }
    const p = plan();
    if (!p.ok) return;
    const un = $('t_unarmed').checked ? '&unarmed=1' : '';
    if (!$('t_repeat').checked) { await run('tapster.tap', 'width_ms=' + p1(p.w) + un); return; }
    await run('tapster.repeat', 'width_ms=' + p1(p.w) + '&period_ms=' + p1(p.period) + '&count=0&max_s=' +
      Math.round(dur.value) + un);
  });

  $('t_switch').addEventListener('click', async () => {
    const on = !!(u.info.app.alive & 1);
    switchPending = on ? 'switching off…' : 'arming…';
    render();
    const r = await run(on ? 'tapster.disarm' : 'tapster.arm', '');
    if (!r.ok) switchPending = '';
    render();
  });

  // ---- job results ----
  let lastShown = 0;
  u.onJob(async (j, prev) => {
    if (switchPending && j.state === 'running' && isTipJob(j)) switchPending = '';
    render();
    if (j.state !== 'done' || j.job === lastShown) return;
    lastShown = j.job;
    let n = '?';                 // the final count: /api/info now, not the last poll
    try { n = (await (await fetch('/api/info', {cache: 'no-store'})).json()).app.pulses; } catch (e) { /* '?' */ }
    const m = j.message || '', a = j.action;
    if (prev && prev.state === 'running' && j.job === prev.job) {
      if (a === 'tapster.arm') u.toast(j.pass ? 'Tip on: ' + m : m || 'arm failed', j.pass ? '' : 'err');
      else if (a === 'tapster.disarm') u.toast('Tip off: ' + m, j.pass ? '' : 'err');
      else if (a === 'tapster.repeat') u.toast(finished(j, n), j.pass ? '' : 'err');
      else if (a === 'tapster.tap' && !j.pass) u.toast('Tap: ' + m, 'err');
    }
    if (/^tapster\.(tap|repeat)$/.test(a)) $('s_last').textContent = 'Last run: ' + finished(j, n);
  });
  /* a repeat run ends at its time limit: that is the normal, successful end */
  function finished(j, n) {
    const m = j.message || '', lim = /stopped at the (\d+) s limit/.exec(m);
    if (lim) return 'done: ran ' + lim[1] + ' s, ' + n + ' touches.';
    if (/cancel/i.test(m)) return 'stopped: ' + n + ' touches.';
    return (j.pass ? '' : 'failed: ') + m;
  }

  // ---- render from what the device reports ----
  function render() {
    const j = u.info, job = u.job;
    if (!j || !j.app) return;
    const a = j.app, hid = a.owner === 'hid', alive = !!(a.alive & 1), armed = !!(a.armed & 1);
    const running = job && job.state === 'running';
    const tipJob = isTipJob(job), pulseJob = isPulseJob(job);
    // switch
    const sw = $('t_switch');
    sw.setAttribute('aria-checked', String(alive));
    const pend = tipJob ? (job.action === 'tapster.arm' ? 'arming…' : 'switching off…') : switchPending;
    sw.classList.toggle('pending', !!pend);
    sw.disabled = hid || running || !!switchPending;
    $('t_tipstate').textContent = pend || (hid ? 'driven by the HID host tool'
      : running ? 'a run is in progress: stop it to switch the tip'
      : alive ? 'on: the clicker is playing' : armed ? 'armed, but the clicker is not playing' : 'off');
    $('t_hidnote').hidden = !hid;
    // main button
    const go = $('t_go'), p = plan(), rep = $('t_repeat').checked;
    let why = '';
    if (pulseJob) {
      go.textContent = 'Stop';
      go.className = 'btn danger';
      go.disabled = false;
      why = (job.action === 'tapster.repeat' ? 'Running: ' : 'Tapping: ') + a.pulses + ' touches so far.';
    } else {
      go.textContent = rep ? 'Start' : 'Tap';
      go.className = 'btn';
      why = hid ? 'The HID host tool is driving the tip.'
        : running ? 'Another job is running: ' + u.actionTitle(job.action) + '.'
        : !p.ok ? p.why
        : !a.alarm_ok ? 'The pulse timer is not available.'
        : !alive && !$('t_unarmed').checked ? 'The tip is off: switch it on first.' : '';
      go.disabled = !!why;
    }
    $('t_why').textContent = why;
    // status
    $('s_pulses').textContent = String(a.pulses);
    $('s_width').textContent = a.last_width_us ? (a.last_width_us / 1000).toFixed(3) + ' ms' : '-';
    $('s_tip').textContent = alive ? 'on' : armed ? 'armed, idle' : 'off';
    $('s_owner').textContent = a.owner === 'web' ? 'web' : hid ? 'HID tool' : 'nobody';
    // details
    const pp = (x) => !x ? '?' : (x.driven ? 'driven ' + (x.out ? 'high' : 'low') : 'not driven') + ', pad ' + (x.level ? 'high' : 'low');
    const pins = a.pins || {};
    kv($('t_pins'), [
      ['Pulse line', pins.pulse && pins.pulse.driven && pins.pulse.out && !pins.pulse.level
        ? 'driven high, pad reads low (expected with the level-converter wiring)' : pp(pins.pulse)],
      ['ON button', pins.on], ['PLAY button', pins.play], ['Readback input', pins.readback ? 'high' : 'low'],
      ['Probe output', pp(pins.probe)],
      ['HID host keep-alive', (a.host_timeout_ms ? a.host_timeout_ms + ' ms' : 'off') +
        (a.host_timeouts ? ' (expired ' + a.host_timeouts + '× since boot)' : '')],
      ['HID reports in / out', a.hid_out + ' / ' + a.hid_in],
      ['Pulse timer', a.alarm_ok ? 'ok' : 'NOT AVAILABLE'],
      ['Job', job && job.state !== 'idle' ? '#' + job.job + ' ' + job.action + ' ' + job.state + ': ' +
        (job.state === 'running' ? job.step : (job.pass ? 'PASS ' : 'FAIL ') + (job.message || '')) : 'none yet']]);
  }
  u.onInfo(render);
  controls();
})();
