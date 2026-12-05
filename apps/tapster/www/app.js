// SPDX-License-Identifier: Apache-2.0
// tapster page: tap controls and the tip state on top of the shared shell (/usbnic.js).
'use strict';
(async function () {
  const u = await usbnic.start({title: 'tapster', rows: [
    ['usb_layout', 'USB layout'], ['app.hid_out', 'HID reports in'], ['app.hid_in', 'HID reports out']]});
  const {$, el} = u;
  const tips = (m, n) => {
    const l = [];
    for (let i = 0; i < n; i++) if (m & (1 << i)) l.push('tip ' + i);
    return l.length ? l.join(', ') : 'none';
  };
  const pp = (p) => !p ? '?' : (p.driven ? 'driven ' + (p.out ? 'high' : 'low') : 'not driven') +
    ', pad ' + (p.level ? 'high' : 'low');

  async function run(id, params) {
    $('t_msg').textContent = '';
    const r = await u.startAction(id, params);
    if (!r.ok) {
      $('t_msg').textContent = r.status === 409 && r.job ? 'another job is running (job ' + r.job + ')'
        : 'refused: ' + r.status + ' ' + (r.why && r.why !== 'refused' ? r.why : r.status === 400 ? 'check the values' : '');
    }
  }
  const v = (id) => $(id).value.trim();
  const un = () => ($('t_unarmed').checked ? '&unarmed=1' : '');
  $('t_tap').addEventListener('click', () => run('tapster.tap', 'width_ms=' + v('t_width') + un()));
  $('t_start').addEventListener('click', () => run('tapster.repeat',
    new URLSearchParams({width_ms: v('t_width'), period_ms: v('t_period'), count: v('t_count'),
      max_s: v('t_max')}).toString() + un()));
  const stop = () => u.api('/api/job/cancel', {method: 'POST'});
  $('t_stop').addEventListener('click', stop);
  $('t_arm').addEventListener('click', () => {
    if (confirm('Arm the tip: presses the clicker\'s ON/PLAY buttons until it plays (up to ~10 s). Continue?'))
      run('tapster.arm', '');
  });
  $('t_disarm').addEventListener('click', () => run('tapster.disarm', ''));

  /* running banner: shown whenever someone drives the tip, also on page load */
  function banner(a) {
    const b = $('t_banner');
    b.textContent = '';
    b.hidden = a.owner !== 'web' && a.owner !== 'hid';
    if (b.hidden) return;
    if (a.owner === 'web') {
      b.appendChild(el('strong', 'The tip is running (web job): ' + a.pulses + ' pulses so far. '));
      const s = el('button', 'Stop');
      s.addEventListener('click', stop);
      b.appendChild(s);
    } else {
      b.appendChild(el('strong', 'The tip is driven by the HID host tool (tapsterctl); the buttons here are refused until it is done.'));
    }
  }

  u.onInfo((j) => {
    const a = j.app || {}, n = a.tips || 0, t = $('tip'), p = a.pins || {};
    banner(a);
    $('t_armed').textContent = a.alive & 1 ? '' : 'not armed: taps are refused (the clicker is not playing)';
    t.textContent = '';
    [['Driven by', a.owner === 'web' ? 'this page / web actions' : a.owner === 'hid' ? 'the HID host tool' : 'nobody'],
     ['Armed', tips(a.armed, n)], ['Alive (readback toggling)', tips(a.alive, n)],
     ['Pulses (last web train)', String(a.pulses)],
     ['Last measured width', a.last_width_us ? (a.last_width_us / 1000).toFixed(3) + ' ms' : '-'],
     ['Pulse line (read back)', p.pulse && p.pulse.driven && p.pulse.out && !p.pulse.level
       ? 'driven high, pad reads low (expected with the level-converter wiring)' : pp(p.pulse)], ['ON button', p.on || '?'], ['PLAY button', p.play || '?'],
     ['Readback input', p.readback ? 'high' : 'low'], ['Probe output', pp(p.probe)],
     ['HID host keep-alive', a.host_timeout_ms ? a.host_timeout_ms + ' ms (expired ' + a.host_timeouts + 'x since boot)'
       : 'off' + (a.host_timeouts ? ' (expired ' + a.host_timeouts + 'x since boot)' : '')],
     ['Pulse timer', a.alarm_ok ? 'ok' : 'NOT AVAILABLE']].forEach(([k, val]) => {
      const r = el('tr'); r.appendChild(el('th', k)); r.appendChild(el('td', val)); t.appendChild(r);
    });
  });
})();
