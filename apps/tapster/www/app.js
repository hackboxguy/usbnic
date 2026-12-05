// SPDX-License-Identifier: Apache-2.0
// tapster page: tip status on top of the shared shell (/usbnic.js).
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
  const pinRows = (p) => [['Pulse line (read back)', pp(p.pulse)], ['ON button', p.on || '?'],
    ['PLAY button', p.play || '?'], ['Readback input', p.readback ? 'high' : 'low'],
    ['Probe output', pp(p.probe)]];
  u.onInfo((j) => {
    const a = j.app || {}, n = a.tips || 0, t = $('tip');
    t.textContent = '';
    [['Driving now', a.active ? 'yes (flash writes held back)' : 'no'],
     ['Busy', tips(a.busy, n)], ['Armed', tips(a.armed, n)],
     ['Alive (readback toggling)', tips(a.alive, n)],
     ['Pulse timer', a.alarm_ok ? 'ok' : 'NOT AVAILABLE']].concat(pinRows(a.pins || {})).forEach(([k, v]) => {
      const r = el('tr'); r.appendChild(el('th', k)); r.appendChild(el('td', v)); t.appendChild(r);
    });
  });
})();
