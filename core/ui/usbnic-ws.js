// SPDX-License-Identifier: Apache-2.0
// usbnic live stream (core/ui), served as /usbnic-ws.js to app pages that
// want data pushed. Load it after /usbnic.js:
//
//   const s = usbnic.stream(u, {status: box});   // u from usbnic.start()
//   const log = s.channel('log', (data) => ...);  // data: string (text) or Uint8Array (binary)
//   log.send('{"kb":64}');                        // text to the app's channel (<= 255 bytes, printable ASCII)
//
// One WebSocket per device (GET /api/ws), shared by every channel of the
// page. The per-boot token goes in the subprotocol list, never in the URL.
// The device keeps one stream: the newest page takes it over and the older
// one is closed with 4000. A page that was taken over says so and waits for
// the user (no reconnect loop between two tabs); after any other end
// (unplug, device restart, network) it reconnects by itself, 1 s, 2 s, 4 s ...
// up to 30 s apart, and not while the tab is hidden (a background tab must
// not take the stream from the one in front).
// The browser answers the device's pings itself and does not tell the page,
// so a stream that died without a close (the device left the bus and came
// back) is noticed from /api/info: ws.connected false, or ws.opens grown
// past ours, on two polls in a row.
'use strict';
usbnic.stream = (u, opts = {}) => {
  const {el} = u;
  const RETRY_MIN = 1000, RETRY_MAX = 30000;
  const chans = new Map();                 // name -> {name, on, num, ok, why, send}
  const s = {state: 'idle', closeCode: null, attempts: 0, opens: 0, retryMs: 0, channels: chans};
  let ws = null, names = [], retry = 0, retryTimer = null, openedAt = 0, myOpens = null, stale = 0;

  // ---- status line (optional): state, and the take-back button after a takeover ----
  const box = opts.status || null;
  let txt = null, back = null;
  if (box) {
    box.textContent = '';
    box.classList.add('stream');
    const dot = el('span', null, 'dot');
    txt = el('span', '');
    back = el('button', 'Take it back', 'btn small');
    back.hidden = true;
    back.addEventListener('click', () => s.connect());
    box.appendChild(dot); box.appendChild(txt); box.appendChild(back);
    s.dot = dot;
  }
  const LABEL = {
    idle: ['', 'live view off'], connecting: ['warn', 'live view: connecting'],
    open: ['ok', 'live view on'], retrying: ['warn', 'live view: reconnecting'],
    taken: ['bad', 'live view moved to another tab or window of this device'],
    closed: ['', 'live view closed'],
  };
  function setState(st, detail) {
    s.state = st;
    if (box) {
      const [c, t] = LABEL[st];
      s.dot.className = 'dot ' + c;
      txt.textContent = t + (detail ? ' (' + detail + ')' : '');
      back.hidden = st !== 'taken';
      box.dataset.state = st;
    }
    if (opts.onState) opts.onState(st, detail);
  }

  function sendRaw(tag, text) {
    if (ws && ws.readyState === WebSocket.OPEN) { ws.send(String.fromCharCode(48 + tag) + text); return true; }
    return false;
  }
  function subscribe(c) {
    c.num = names.indexOf(c.name) + 1;
    c.ok = null;
    if (c.num > 0) sendRaw(0, JSON.stringify({sub: c.name}));
    else { c.ok = false; c.why = 'the device has no channel ' + c.name; }
  }

  function onMessage(ev) {
    let tag, data;
    if (typeof ev.data === 'string') { tag = ev.data.charCodeAt(0) - 48; data = ev.data.slice(1); }
    else { const b = new Uint8Array(ev.data); tag = b[0] - 48; data = b.subarray(1); }
    if (tag === 0) {
      let m;
      try { m = JSON.parse(data); } catch (e) { return; }
      if (m.hello) {
        names = m.channels || [];
        retry = 0;
        s.opens++;
        setState('open');
        chans.forEach(subscribe);
      } else if (m.sub !== undefined) {
        const c = chans.get(m.sub);
        if (c) { c.ok = !!m.ok; c.why = m.why || null; if (c.onSub) c.onSub(c.ok, c.why); }
      }
      return;
    }
    const name = names[tag - 1];
    const c = name && chans.get(name);
    if (c) c.on(data);
  }

  s.connect = () => {
    clearTimeout(retryTimer);
    retryTimer = null;
    if (ws) { const old = ws; ws = null; old.onclose = old.onmessage = old.onerror = null; try { old.close(1000); } catch (e) { /* gone */ } }
    s.attempts++;
    myOpens = null; stale = 0;
    setState('connecting');
    let w;
    try {
      w = new WebSocket('ws://' + location.host + '/api/ws', ['usbnic.1', 't.' + u.boot.token]);
    } catch (e) {                          // a CSP that does not allow it throws here
      setState('closed', e.message);
      return;
    }
    w.binaryType = 'arraybuffer';
    ws = w;
    openedAt = performance.now();
    w.onmessage = onMessage;
    w.onclose = (ev) => {
      if (ws !== w) return;
      ws = null;
      s.closeCode = ev.code;
      chans.forEach((c) => { c.ok = null; });
      if (ev.code === 4000) { setState('taken'); return; }     // newest wins: wait for the user
      if (s.state === 'closed') return;
      later();
    };
  };
  function later() {
    retry = retry ? Math.min(RETRY_MAX, retry * 2) : RETRY_MIN;
    s.retryMs = retry;
    setState('retrying', 'next try in ' + Math.round(retry / 1000) + ' s');
    retryTimer = setTimeout(() => {
      retryTimer = null;
      if (document.hidden) { setState('retrying', 'when this tab is shown'); return; }
      s.connect();
    }, retry);
  }
  document.addEventListener('visibilitychange', () => {
    if (!document.hidden && s.state === 'retrying' && !retryTimer) s.connect();
  });
  s.close = () => {
    clearTimeout(retryTimer);
    setState('closed');
    if (ws) { const w = ws; ws = null; try { w.close(1000); } catch (e) { /* gone */ } }
  };

  // a dead stream: the device no longer has it (see the top of the file)
  u.onInfo((j) => {
    const w = j.ws;
    if (!w || !ws || s.state !== 'open') { stale = 0; return; }
    if (myOpens === null) { if (performance.now() - openedAt > 500) myOpens = w.opens; return; }
    const dead = !w.connected || w.opens > myOpens;
    stale = dead ? stale + 1 : 0;
    if (stale >= 2) {
      const gone = ws; ws = null;
      gone.onclose = gone.onmessage = null;
      try { gone.close(1000); } catch (e) { /* gone */ }
      stale = 0;
      if (w.connected) setState('taken');              // another page's stream is the open one
      else later();
    }
  });

  s.channel = (name, on, onSub) => {
    const c = {name, on, onSub, num: 0, ok: null, why: null};
    c.send = (text) => c.num > 0 && sendRaw(c.num, text);
    c.unsub = () => { chans.delete(name); sendRaw(0, JSON.stringify({unsub: name})); };
    chans.set(name, c);
    if (s.state === 'open') subscribe(c);
    return c;
  };

  if (opts.autostart !== false) s.connect();
  return s;
};
