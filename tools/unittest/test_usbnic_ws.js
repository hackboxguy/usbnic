// SPDX-License-Identifier: Apache-2.0
// Unit test of core/ui/usbnic-ws.js (node, no packages): the reconnect rules
// with a fake WebSocket, fake timers and a fake page shell.
//   node test_usbnic_ws.js path/to/usbnic-ws.js
'use strict';
const fs = require('fs');
const vm = require('vm');

let checks = 0, failures = 0;
function check(ok, what) {
  checks++;
  if (!ok) { failures++; console.log('FAIL ' + what); }
}

function world() {
  // fake time and timers
  let now = 0, timers = [], tid = 0;
  const setTimeout_ = (fn, ms) => { timers.push({id: ++tid, at: now + ms, fn}); return tid; };
  const clearTimeout_ = (id) => { timers = timers.filter((t) => t.id !== id); };
  function advance(ms) {
    const end = now + ms;
    for (;;) {
      timers.sort((a, b) => a.at - b.at);
      const t = timers[0];
      if (!t || t.at > end) break;
      timers.shift();
      now = t.at;
      t.fn();
    }
    now = end;
  }
  // fake WebSocket: the test drives open/messages/close
  const sockets = [];
  class WS {
    constructor(url, protocols) {
      this.url = url; this.protocols = protocols; this.readyState = 0; this.sent = []; this.closedBy = null;
      sockets.push(this);
    }
    send(d) { this.sent.push(d); }
    close(code) { this.closedBy = code; this.readyState = 3; }
    // test side
    open(channels) { this.readyState = 1; this.onmessage({data: '0' + JSON.stringify({hello: 1, api: 1, channels})}); }
    msg(d) { this.onmessage({data: d}); }
    end(code) { this.readyState = 3; if (this.onclose) this.onclose({code}); }
  }
  WS.OPEN = 1;
  const listeners = {};
  const document = {
    hidden: false,
    addEventListener: (ev, fn) => { (listeners[ev] = listeners[ev] || []).push(fn); },
    fire: (ev) => (listeners[ev] || []).forEach((fn) => fn()),
  };
  const infoHooks = [];
  const u = {el: () => ({}), boot: {token: 'T0'}, onInfo: (fn) => infoHooks.push(fn)};
  const ctx = {
    usbnic: {}, WebSocket: WS, document, location: {host: '10.0.0.1'},
    performance: {now: () => now}, setTimeout: setTimeout_, clearTimeout: clearTimeout_,
    JSON, String, Math, Map, Uint8Array,
  };
  vm.createContext(ctx);
  vm.runInContext(fs.readFileSync(process.argv[2], 'utf8'), ctx);
  return {ctx, u, sockets, advance, document, info: (j) => infoHooks.forEach((fn) => fn(j)), now: () => now};
}

// open, subscribe, messages to the right channel, token not in the URL
{
  const w = world();
  const s = w.ctx.usbnic.stream(w.u);
  const got = [];
  s.channel('log', (d) => got.push(d));
  check(w.sockets.length === 1, 'one socket on start');
  const ws = w.sockets[0];
  check(ws.url === 'ws://10.0.0.1/api/ws' && !ws.url.includes('T0'), 'URL without the token');
  check(ws.protocols[0] === 'usbnic.1' && ws.protocols[1] === 't.T0', 'token as a subprotocol');
  ws.open(['log', 'probe.stream']);
  check(s.state === 'open', 'open after hello');
  check(ws.sent.includes('0{"sub":"log"}'), 'subscribes after hello');
  ws.msg('0' + JSON.stringify({sub: 'log', ok: true}));
  check(s.channels.get('log').ok === true, 'sub answer recorded');
  ws.msg('1hello text');
  ws.msg(new Uint8Array([49, 65, 66]).buffer);
  ws.msg('2not mine');
  check(got.length === 2 && got[0] === 'hello text' && got[1][0] === 65 && got[1].length === 2, 'channel 1 delivered, tag removed');
  const st = s.channel('probe.stream', () => {});
  check(ws.sent.includes('0{"sub":"probe.stream"}'), 'a channel added while open subscribes at once');
  check(st.send('{"kb":1}') && ws.sent.includes('2{"kb":1}'), 'send goes with the channel tag');
  const none = s.channel('nope', () => {});
  check(none.ok === false && !ws.sent.includes('0{"sub":"nope"}'), 'a channel the device lacks is not asked for');
}

// takeover: no reconnect, ever, until the user asks
{
  const w = world();
  const s = w.ctx.usbnic.stream(w.u);
  w.sockets[0].open(['log']);
  w.sockets[0].end(4000);
  check(s.state === 'taken', 'state taken after 4000');
  w.advance(10 * 60 * 1000);
  check(w.sockets.length === 1, 'no reconnect in 10 min after a takeover');
  s.connect();
  check(w.sockets.length === 2, 'reconnect only when asked');
}

// a plain drop: backoff 1, 2, 4, 8, 16, 30, 30 s; reset after a successful open
{
  const w = world();
  const s = w.ctx.usbnic.stream(w.u);
  w.sockets[0].open(['log']);
  w.sockets[0].end(1006);
  const gaps = [];
  for (let i = 0; i < 7; i++) {
    const n = w.sockets.length, t0 = w.now();
    while (w.sockets.length === n) w.advance(100);
    gaps.push(w.now() - t0);
    w.sockets[w.sockets.length - 1].end(1006);      // the try fails
  }
  check(JSON.stringify(gaps) === '[1000,2000,4000,8000,16000,30000,30000]', 'backoff ' + JSON.stringify(gaps));
  while (s.state !== 'connecting') w.advance(100);
  w.sockets[w.sockets.length - 1].open(['log']);
  w.sockets[w.sockets.length - 1].end(1006);
  const n = w.sockets.length;
  w.advance(1000);
  check(w.sockets.length === n + 1, 'backoff starts at 1 s again after an open');
  check(s.attempts === w.sockets.length, 'attempts counts every socket');
}

// a hidden tab does not reconnect until it is shown
{
  const w = world();
  w.ctx.usbnic.stream(w.u);
  w.sockets[0].open(['log']);
  w.document.hidden = true;
  w.sockets[0].end(1006);
  w.advance(5 * 60 * 1000);
  check(w.sockets.length === 1, 'hidden: no reconnect');
  w.document.hidden = false;
  w.document.fire('visibilitychange');
  check(w.sockets.length === 2, 'shown: reconnects at once');
}

// a new token after a device restart is used by the next try
{
  const w = world();
  w.ctx.usbnic.stream(w.u);
  w.sockets[0].open(['log']);
  w.u.boot = {token: 'T1'};
  w.sockets[0].end(1006);
  w.advance(1000);
  check(w.sockets[1].protocols[1] === 't.T1', 'the current token on reconnect');
}

// a dead stream noticed from /api/info: two polls in a row
{
  const w = world();
  const s = w.ctx.usbnic.stream(w.u);
  w.sockets[0].open(['log']);
  w.advance(1000);
  w.info({ws: {connected: true, opens: 5}});           // ours is the 5th
  w.info({ws: {connected: true, opens: 5}});
  check(s.state === 'open', 'alive while the device has it');
  w.info({ws: {connected: false, opens: 5}});
  check(s.state === 'open', 'one poll is not enough');
  w.info({ws: {connected: false, opens: 5}});
  check(s.state === 'retrying' && w.sockets[0].closedBy === 1000, 'two polls: closed, retrying');
  w.advance(1000);
  check(w.sockets.length === 2, 'retried after 1 s');
  w.sockets[1].open(['log']);
  w.advance(1000);
  w.info({ws: {connected: true, opens: 6}});
  w.info({ws: {connected: true, opens: 7}});         // someone else opened, our 4000 never came
  w.info({ws: {connected: true, opens: 7}});
  check(s.state === 'taken', 'opens grown past ours: taken, no retry');
  w.advance(60000);
  check(w.sockets.length === 2, 'no retry after a silent takeover');
}

// close() by the page: no retry
{
  const w = world();
  const s = w.ctx.usbnic.stream(w.u);
  w.sockets[0].open(['log']);
  s.close();
  w.advance(60000);
  check(s.state === 'closed' && w.sockets.length === 1, 'closed by the page: stays closed');
}

console.log(checks + ' checks, ' + failures + ' failures');
process.exit(failures ? 1 : 0);
