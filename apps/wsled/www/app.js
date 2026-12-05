// SPDX-License-Identifier: Apache-2.0
// wsled page: LED controls on top of the shared shell (/usbnic.js). The
// preview shows what the device reports, not what was asked for.
'use strict';
(async function () {
  const u = await usbnic.start();
  const {$, el} = u;
  let synced = false;

  const bri = u.slider({label: 'Brightness', min: 0, max: 255, value: 64, round: Math.round,
    fmt: (v) => Math.round(v * 100 / 255) + ' %', scale: ['0', '100 %']});
  const per = u.slider({label: 'Period', min: 50, max: 60000, log: true, value: 2000,
    round: (v) => (v < 1000 ? Math.round(v / 10) * 10 : Math.round(v / 100) * 100),
    fmt: (v) => (v < 1000 ? v + ' ms' : (v / 1000).toFixed(1) + ' s'), scale: ['50 ms', '60 s']});
  $('w_sliders').appendChild(bri.root);
  $('w_sliders').appendChild(per.root);
  const patternNeedsPeriod = () => $('w_pat').value !== 'solid';
  const showPeriod = () => { per.root.hidden = !patternNeedsPeriod(); };
  $('w_pat').addEventListener('change', showPeriod);

  async function run(id, params) {
    const r = await u.startAction(id, params);
    if (!r.ok) u.toast(u.why(r), 'err');
  }
  $('w_set').addEventListener('click', () => run('wsled.set', new URLSearchParams({
    color: $('w_color').value.slice(1), brightness: String(bri.value), pattern: $('w_pat').value,
    period: String(per.value), count: $('w_count').value}).toString()));
  $('w_off').addEventListener('click', () => run('wsled.off', ''));

  u.onInfo((j) => {
    const a = j.app || {};
    if (!synced && a.color) {                    // controls start from the device's state
      synced = true;
      $('w_color').value = '#' + a.color;
      bri.set(a.brightness);
      $('w_pat').value = a.pattern;
      per.set(a.period_ms);
      $('w_count').max = a.max_leds; $('w_count').value = a.count;
      showPeriod();
      $('stripnote').textContent = a.strip_pin >= 0
        ? `An external strip on GP${a.strip_pin} gets all ${a.max_leds} pixels (GRB, 3.3 V data)` +
          (a.strip_ok ? '.' : ' (strip output failed to start).')
        : 'This board has no strip output: one LED.';
    }
    const p = $('w_preview');
    p.textContent = '';
    (a.pixels || []).forEach((c) => {
      const d = el('span', '', 'swatch');
      if (/^[0-9a-f]{6}$/i.test(c)) d.style.background = '#' + c;
      d.title = c;
      p.appendChild(d);
    });
    p.hidden = !p.childNodes.length;
    $('w_state').textContent = a.on ? 'On: ' + a.pattern + ', ' + a.count + ' of ' + a.max_leds + ' LEDs, ' +
      Math.round(a.brightness * 100 / 255) + ' % (' + a.frames + ' frames sent)' : 'Off';
  });
})();
