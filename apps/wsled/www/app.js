// SPDX-License-Identifier: Apache-2.0
// wsled page: LED controls on top of the shared shell (/usbnic.js).
'use strict';
(async function () {
  const u = await usbnic.start({title: 'wsled', rows: [
    ['app.on', 'LEDs on'], ['app.pattern', 'Pattern'], ['app.color', 'Colour'],
    ['app.brightness', 'Brightness'], ['app.count', 'LEDs driven'], ['app.max_leds', 'LEDs max'],
    ['app.strip_pin', 'Strip pin'], ['app.frames', 'Frames sent']]});
  const {$, el} = u;
  let synced = false;

  $('w_bri').addEventListener('input', () => { $('w_briv').textContent = $('w_bri').value; });

  async function run(id, params) {
    $('w_msg').textContent = '';
    const r = await u.startAction(id, params);
    $('w_msg').textContent = r.ok ? '' : 'refused: ' + r.status + ' ' + (r.why || '');
  }
  $('w_set').addEventListener('click', () => run('wsled.set', new URLSearchParams({
    color: $('w_color').value.slice(1), brightness: $('w_bri').value, pattern: $('w_pat').value,
    period: $('w_period').value, count: $('w_count').value}).toString()));
  $('w_off').addEventListener('click', () => run('wsled.off', ''));

  u.onInfo((j) => {
    const a = j.app || {};
    if (!synced && a.color) {                    // controls start from the device's state
      synced = true;
      $('w_color').value = '#' + a.color;
      $('w_bri').value = a.brightness; $('w_briv').textContent = a.brightness;
      $('w_pat').value = a.pattern;
      $('w_period').value = a.period_ms;
      $('w_count').max = a.max_leds; $('w_count').value = a.count;
      $('stripnote').textContent = a.strip_pin >= 0
        ? `An external strip on GP${a.strip_pin} gets all ${a.max_leds} pixels (GRB, 3.3 V data)` +
          (a.strip_ok ? '.' : ' (strip output failed to start).')
        : 'This board has no strip output: one LED.';
    }
    const p = $('w_preview');
    p.textContent = '';
    (a.pixels || []).forEach((c) => {
      const d = el('span', '', 'px'); d.style.background = '#' + c; d.title = c; p.appendChild(d);
    });
    if (!a.on) p.appendChild(el('span', 'off', 'hint'));
  });
})();
