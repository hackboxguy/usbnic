// SPDX-License-Identifier: Apache-2.0
// can page: the bus state (what the device reports), open/close, the slcan
// service switch, counters.
'use strict';
(async function () {
  const u = await usbnic.start();
  const {$} = u;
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
    if (!r.ok) u.toast(u.why(r), 'err');
  }
  $('c_open').addEventListener('click', () => run('can.bus',
    new URLSearchParams({mode: $('c_mode').value, bitrate: $('c_rate').value}).toString()));
  $('c_close').addEventListener('click', () => run('can.bus', 'mode=closed'));
  $('c_slcan').addEventListener('click', () =>
    run('can.slcan', 'on=' + ($('c_slcan').getAttribute('aria-checked') === 'true' ? '0' : '1')));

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
    $('c_open').disabled = open;
    $('c_close').disabled = !open;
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
      ['received', a.rx], ['sent', a.tx], ['waiting to be sent', a.tx_queued],
      ['lost in the controller', a.overflow_controller, a.overflow_controller ? 'bad' : ''],
      ['lost in the ring (PC too slow)', a.overflow_ring, a.overflow_ring ? 'bad' : ''],
      ['lost on the network', a.overflow_network, a.overflow_network ? 'bad' : ''],
      ['received with no slcan client', a.no_client],
      ['error counters TEC / REC', a.tec + ' / ' + a.rec],
      ['malformed slcan commands (connection closed)', a.malformed],
    ]);
  });
})();
