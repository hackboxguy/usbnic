// SPDX-License-Identifier: Apache-2.0
// usbnic page shell (core/ui), served as /usbnic.js to every app page and to /system.
//
//   const u = await usbnic.start({page: 'app'});     // or 'system' (core only)
//
// start() loads /api/session (token, names) and builds what every page has:
//   <header id="top">  app name, link state (leased / no lease / reconnecting),
//                      firmware version, a gear to /system (on /system: back to the app)
//   job banner         while a job runs: its action and step, with Stop
//   toasts             u.toast(text, 'err'): the device's refusal text, never as HTML
// It polls /api/info (u.onInfo) and /api/job (u.onJob) for the page.
// Components: u.slider({...}), u.kv(table, rows), u.actionsList(box).
// u.api(path, opts) is fetch() with the per-boot token on POSTs. Everything the
// device sends is set with textContent. No external URLs; no inline script.
'use strict';
window.usbnic = (() => {
  const $ = (id) => document.getElementById(id);
  function el(tag, text, cls) {
    const e = document.createElement(tag);
    if (text !== undefined && text !== null) e.textContent = text;
    if (cls) e.className = cls;
    return e;
  }
  const SVGNS = 'http://www.w3.org/2000/svg';
  function icon(shapes) {               // [['circle', {cx:..}], ['path', {d:..}]]
    const s = document.createElementNS(SVGNS, 'svg');
    s.setAttribute('viewBox', '0 0 24 24'); s.setAttribute('aria-hidden', 'true');
    shapes.forEach(([t, a]) => {
      const e = document.createElementNS(SVGNS, t);
      Object.keys(a).forEach((k) => e.setAttribute(k, a[k]));
      s.appendChild(e);
    });
    return s;
  }
  const GEAR = [['circle', {cx: 12, cy: 12, r: 3}], ['circle', {cx: 12, cy: 12, r: 7}],
    ['path', {d: 'M12 2v3M12 19v3M2 12h3M19 12h3M4.9 4.9l2.1 2.1M17 17l2.1 2.1M4.9 19.1L7 17M17 7l2.1-2.1'}]];
  const BACK = [['path', {d: 'M15 5l-7 7 7 7'}]];

  const u = {$, el, boot: null, info: null, job: null, actions: [], proxyState: 'pending', method: 'other'};
  const infoHooks = [], jobHooks = [];
  /* a hook added after the first poll also gets the current state, on the next
   * tick: the rest of the app's script (its consts) is initialised by then */
  u.onInfo = (fn) => { infoHooks.push(fn); if (u.info) setTimeout(() => fn(u.info), 0); };
  u.onJob = (fn) => { jobHooks.push(fn); if (u.job) setTimeout(() => fn(u.job, null), 0); };

  u.api = (path, opts = {}) => {
    const o = Object.assign({cache: 'no-store'}, opts);
    if ((o.method || 'GET') !== 'GET') o.headers = Object.assign({[u.boot.token_header]: u.boot.token}, o.headers || {});
    return fetch(path, o);
  };

  // ---- toasts: at the top, under the header and the job banner (a toast at
  // the bottom covered the main button on a phone; one over the banner would
  // cover its Stop) ----
  let toasts = null;
  function placeToasts() {
    if (!toasts) return;
    const b = banner && !banner.hidden ? banner : $('top');
    toasts.style.top = Math.round(b ? b.getBoundingClientRect().bottom + 8 : 8) + 'px';
  }
  u.toast = (text, kind) => {
    if (!toasts) { toasts = el('div', null, 'toasts'); toasts.setAttribute('aria-live', 'polite'); document.body.appendChild(toasts); }
    placeToasts();
    const t = el('div', null, 'toast' + (kind ? ' ' + kind : ''));
    t.setAttribute('role', kind === 'err' ? 'alert' : 'status');
    t.appendChild(el('span', text));
    const x = el('button', '×', 'x'); x.setAttribute('aria-label', 'dismiss');
    const close = () => t.remove();
    x.addEventListener('click', close);
    t.appendChild(x);
    toasts.appendChild(t);
    while (toasts.children.length > 3) toasts.firstChild.remove();
    setTimeout(close, kind === 'err' ? 8000 : 4000);
  };
  /* the device's reason for a refused request, as a short line */
  u.why = (r) => (r.status === 409 && r.job && !r.why ? 'another job is running (job ' + r.job + ')'
    : (r.why && r.why !== 'refused' ? r.why : r.status === 400 ? 'the device rejected the values' : 'refused')) +
    ' (' + r.status + ')';

  // ---- settings remembered in this browser (not on the device) ----
  u.store = {
    get(k, def) { try { const v = localStorage.getItem('usbnic.' + k); return v === null ? def : JSON.parse(v); } catch (e) { return def; } },
    set(k, v) { try { localStorage.setItem('usbnic.' + k, JSON.stringify(v)); } catch (e) { /* private mode */ } },
  };

  // ---- key/value table ----
  u.kv = (t, rows) => {
    t.textContent = '';
    rows.forEach(([k, v, cls]) => {
      const tr = el('tr');
      tr.appendChild(el('th', k));
      tr.appendChild(el('td', v === undefined || v === null ? '-' : String(v), cls));
      t.appendChild(tr);
    });
  };

  // ---- header and banner ----
  let page = 'app', banner = null, linkDot, linkText, verEl, bannerText, bannerStop;
  function header() {
    const h = $('top');
    h.className = 'top';
    h.textContent = '';
    if (page === 'system') {
      const back = el('a', null, 'iconbtn'); back.href = '/'; back.setAttribute('aria-label', 'back to the app page');
      back.appendChild(icon(BACK));
      h.appendChild(back);
      h.appendChild(el('h1', 'System'));
    } else {
      h.appendChild(el('h1', u.boot.app));
    }
    const link = el('div', null, 'link');
    linkDot = el('span', null, 'dot'); linkText = el('span', 'connecting');
    link.appendChild(linkDot); link.appendChild(linkText);
    h.appendChild(link);
    verEl = el('span', '', 'ver');
    h.appendChild(verEl);
    if (page !== 'system') {
      const g = el('a', null, 'iconbtn'); g.href = '/system'; g.setAttribute('aria-label', 'system: firmware, network, log');
      g.appendChild(icon(GEAR));
      h.appendChild(g);
    }
    banner = el('div', null, 'banner'); banner.hidden = true; banner.setAttribute('role', 'status');
    bannerText = el('span', '', 'what');
    bannerStop = el('button', 'Stop', 'btn danger small');
    bannerStop.addEventListener('click', u.cancelJob);
    banner.appendChild(bannerText); banner.appendChild(bannerStop);
    h.after(banner);
  }
  function setLink(state) {
    const m = {leased: ['ok', 'leased'], nolease: ['warn', 'no lease'], down: ['bad', 'reconnecting']}[state];
    linkDot.className = 'dot ' + m[0];
    linkText.textContent = m[1];
    linkDot.parentNode.title = m[1];
  }

  // ---- how the page was reached (shown on /system, used by probe's results) ----
  function reach() {
    const host = location.host;
    if (/^\d+\.\d+\.\d+\.\d+(:\d+)?$/.test(host)) u.method = 'raw IP';
    else if (/\.local$/i.test(location.hostname)) u.method = 'mDNS (.local)';
    else if (/\.usb$/i.test(location.hostname)) u.method = 'device DNS (.usb)';
    u.altUrls = ['http://' + u.boot.ip + '/', 'http://' + u.boot.host + '.local/',
      'http://' + u.boot.host + '.usb/', 'http://' + u.boot.alias + '/'];
  }

  // ---- /api/info ----
  let infoTimer = null, rebootSeen = false;
  async function poll() {
    clearTimeout(infoTimer);
    infoTimer = setTimeout(poll, u.job && u.job.state === 'running' ? 400 : 1000);
    let j;
    try {
      const r = await fetch('/api/info', {cache: 'no-store'});
      const txt = await r.text();
      try { j = JSON.parse(txt); } catch (e) {
        u.proxyState = 'FAIL: /api/info is not JSON (proxy or block page?) status ' + r.status;
        setLink('down');
        return;
      }
    } catch (e) {
      setLink('down');
      return;
    }
    if (j.nonce !== u.boot.nonce && !rebootSeen) {
      /* a new boot has a new token: fetch the session again */
      try {
        const s = await (await fetch('/api/session', {cache: 'no-store'})).json();
        if (s.nonce === j.nonce) { u.boot = s; u.toast('The device restarted.'); }
      } catch (e) { /* next poll */ }
      rebootSeen = j.nonce !== u.boot.nonce;
    }
    /* The device reports the address it saw this browser at. Through a
     * proxy it would see the proxy, not the address it leased. */
    if (j.nonce !== u.boot.nonce) {
      u.proxyState = 'MISMATCH: session ' + u.boot.nonce + ' vs api ' + j.nonce + ' (proxy, or the device rebooted: reload)';
    } else if (u.boot.seen_from !== j.host_ip) {
      u.proxyState = 'MISMATCH: device saw this browser at ' + u.boot.seen_from + ', leased ' + j.host_ip + ' (proxy in the path?)';
    } else {
      u.proxyState = 'pass (nonce ' + j.nonce + ', seen from ' + u.boot.seen_from + ')';
    }
    u.info = j;
    setLink(j.net_state === 'leased' ? 'leased' : 'nolease');
    verEl.textContent = j.fw_build;
    verEl.title = 'firmware ' + j.fw_build + ', built ' + j.build_date;
    infoHooks.forEach((fn) => fn(j));
  }

  // ---- the job (one at a time, any page or script may start it) ----
  let jobTimer = null;
  /* an action's title without its parameter notes: "Tap repeatedly (width_ms, ...)" -> "Tap repeatedly" */
  const title = (id) => { const a = u.actions.find((x) => x.id === id); return a ? a.title.replace(/\s*\(.*$/, '') : id; };
  u.actionTitle = title;
  async function pollJob() {
    clearTimeout(jobTimer);
    let j = null;
    try { j = await (await fetch('/api/job', {cache: 'no-store'})).json(); } catch (e) { /* offline: header shows it */ }
    jobTimer = setTimeout(pollJob, j && j.state === 'running' ? 250 : 1000);
    if (!j) return null;
    const prev = u.job;
    u.job = j;
    const running = j.state === 'running';
    if (banner.hidden !== !running) { banner.hidden = !running; placeToasts(); }
    if (running) {
      const t = title(j.action) + (j.step ? ': ' + j.step : '') + (j.percent ? ' (' + j.percent + ' %)' : '');
      if (bannerText.textContent !== t) bannerText.textContent = t;
      if (!prev || prev.state !== 'running') { clearTimeout(infoTimer); poll(); }
    }
    jobHooks.forEach((fn) => fn(j, prev));
    return j;
  }
  u.pollJob = pollJob;
  u.cancelJob = async () => {
    try {
      const r = await u.api('/api/job/cancel', {method: 'POST'});
      if (!r.ok) u.toast('Stop refused (' + r.status + ')', 'err');
    } catch (e) { u.toast('Stop failed: ' + e.message, 'err'); }
    pollJob();
  };

  /* start an action: params = form-encoded string; file = File/Blob for a source action */
  u.startAction = async (id, params, file) => {
    const path = '/api/action/' + encodeURIComponent(id) + (file && params ? '?' + params : '');
    const opts = {method: 'POST'};
    if (file) { opts.body = file; opts.headers = {'Content-Type': 'application/octet-stream'}; }
    else if (params) { opts.body = params; opts.headers = {'Content-Type': 'application/x-www-form-urlencoded'}; }
    let r;
    try { r = await u.api(path, opts); } catch (e) { return {ok: false, status: 0, why: 'no answer: ' + e.message}; }
    const j = await r.json().catch(() => ({ok: false}));
    pollJob();
    return Object.assign({status: r.status}, j);
  };

  // ---- slider with value bubble (linear or logarithmic) ----
  // opts: label, min, max, log, value, round(v), fmt(v), number: {min, max, step, unit}, warnBelow, scale: [lo, hi]
  // returns {root, value, set(v), setCap(v|null), setDisabled(bool), hint, onchange}
  let sliderN = 0;
  u.slider = (o) => {
    const id = 'sl' + (++sliderN);
    const N = 1000, rnd = o.round || ((v) => v), fmt = o.fmt || String;
    const toPos = (v) => Math.round(N * (o.log ? Math.log(v / o.min) / Math.log(o.max / o.min) : (v - o.min) / (o.max - o.min)));
    const fromPos = (p) => rnd(o.log ? o.min * Math.pow(o.max / o.min, p / N) : o.min + (o.max - o.min) * p / N);
    const root = el('div', null, 'field');
    const head = el('div', null, 'field-head');
    const lab = el('label', o.label); lab.htmlFor = id;
    head.appendChild(lab);
    const val = el('span', null, 'val');
    let num = null, out = null;
    if (o.number) {
      num = el('input'); num.type = 'number'; num.inputMode = 'decimal';
      num.min = o.number.min; num.max = o.number.max; num.step = o.number.step;
      num.setAttribute('aria-label', o.label + ' (' + o.number.unit + ')');
      val.appendChild(num); val.appendChild(el('span', o.number.unit, 'hint'));
    } else {
      out = el('output'); out.htmlFor = id;
      val.appendChild(out);
    }
    head.appendChild(val);
    root.appendChild(head);
    const wrap = el('div', null, 'slider');
    const r = el('input'); r.type = 'range'; r.id = id; r.min = 0; r.max = N; r.step = 1;
    const bub = el('span', '', 'bubble'); bub.setAttribute('aria-hidden', 'true');
    wrap.appendChild(r); wrap.appendChild(bub);
    root.appendChild(wrap);
    if (o.scale) { const s = el('div', null, 'scale'); s.appendChild(el('span', o.scale[0])); s.appendChild(el('span', o.scale[1])); root.appendChild(s); }
    const hint = el('p', '', 'hint'); hint.hidden = true;
    root.appendChild(hint);
    if (o.warnBelow) r.style.setProperty('--wz', (toPos(o.warnBelow) / N * 100) + '%');

    const s = {root, hint, value: o.value, cap: null, onchange: null};
    function show(fromNumber) {
      const p = Math.max(0, Math.min(N, toPos(Math.max(o.min, Math.min(o.max, s.value)))));
      if (!fromNumber) r.value = p;
      r.style.setProperty('--p', (p / N * 100) + '%');
      wrap.style.setProperty('--f', p / N);
      const t = fmt(s.value);
      bub.textContent = t;
      r.setAttribute('aria-valuetext', t);
      if (out) out.textContent = t;
      if (num && !fromNumber && document.activeElement !== num) num.value = s.value;
    }
    s.set = (v) => { s.value = v; if (num) num.classList.remove('invalid'); show(false); };
    s.setCap = (cap) => {
      s.cap = cap;
      r.style.setProperty('--cap', cap === null ? '100%' : (Math.max(0, Math.min(N, toPos(cap))) / N * 100) + '%');
    };
    s.setDisabled = (d) => { r.disabled = d; if (num) num.disabled = d; };
    r.addEventListener('input', () => {
      let v = fromPos(+r.value);
      if (s.cap !== null && v > s.cap) { v = s.cap; r.value = Math.min(+r.value, toPos(s.cap)); }
      s.value = v;
      if (num) num.classList.remove('invalid');
      show(true);
      if (num) num.value = v;
      if (s.onchange) s.onchange(v, 'slider');
    });
    if (num) {
      num.addEventListener('input', () => {
        const v = Number(num.value);
        const okv = num.value.trim() !== '' && isFinite(v) && v >= o.number.min && v <= o.number.max &&
          Math.abs(v * 10 - Math.round(v * 10)) < 1e-6;
        num.classList.toggle('invalid', !okv);
        s.value = okv ? Math.round(v * 10) / 10 : NaN;
        if (okv) show(true);
        if (s.onchange) s.onchange(s.value, 'number');
      });
      num.addEventListener('blur', () => { if (isFinite(s.value)) num.value = s.value; });
    }
    show(false);
    return s;
  };

  // ---- the app's actions, as a generic list (scripting API: POST /api/action/<id>) ----
  u.actionsList = (box) => {
    box.textContent = '';
    if (!u.actions.length) { box.appendChild(el('p', 'This app has no actions.', 'hint')); return; }
    u.actions.forEach((a) => {
      const row = el('div', null, 'act');
      const t = el('div', null, 'title');
      t.appendChild(el('span', a.title + ' '));
      t.appendChild(el('code', a.id, 'hint'));
      row.appendChild(t);
      const params = el('input'); params.type = 'text'; params.placeholder = 'parameters, e.g. a=1&b=2';
      params.setAttribute('aria-label', a.title + ': parameters');
      row.appendChild(params);
      let file = null;
      if (a.flags.includes('needs_source')) { file = el('input'); file.type = 'file'; row.appendChild(file); }
      const go = el('button', 'Start', 'btn small');
      go.addEventListener('click', async () => {
        if (file && !file.files.length) { u.toast('Choose a file first.', 'err'); return; }
        if (a.flags.includes('writes_target') && !confirm(a.title + ': this changes the attached target. Continue?')) return;
        const r = await u.startAction(a.id, params.value.trim(), file ? file.files[0] : null);
        if (!r.ok) u.toast(a.title + ': ' + u.why(r), 'err');
      });
      const line = el('div', null, 'row');
      line.appendChild(go);
      if (a.flags.includes('writes_target')) line.appendChild(el('span', 'writes target', 'warn'));
      row.appendChild(line);
      box.appendChild(row);
    });
    const res = el('p', '', 'hint');
    box.appendChild(res);
    u.onJob((j) => {
      res.textContent = !j || j.state === 'idle' ? 'No job yet.' : j.state === 'running' ? 'Job ' + j.job + ' running.'
        : 'Last job ' + j.job + ' (' + title(j.action) + '): ' + (j.pass ? 'PASS' : 'FAIL') + (j.message ? ': ' + j.message : '');
      res.className = 'hint' + (j && j.state === 'done' ? (j.pass ? ' ok' : ' bad') : '');
    });
  };

  u.start = async ({page: p = 'app'} = {}) => {
    page = p;
    try {
      u.boot = await (await fetch('/api/session', {cache: 'no-store'})).json();
    } catch (e) {
      const h = $('top'); h.className = 'top'; h.textContent = '';
      h.appendChild(el('h1', 'Device not reachable: reload when it is plugged in'));
      throw e;
    }
    header();
    document.title = (page === 'system' ? 'System · ' : '') + u.boot.app + ' · ' + u.boot.host;
    if (u.boot.api !== 1) u.toast('Unsupported API version ' + u.boot.api + ': this page may not work.', 'err');
    reach();
    try { u.actions = (await (await fetch('/api/actions', {cache: 'no-store'})).json()).actions || []; } catch (e) { /* none */ }
    await Promise.all([poll(), pollJob()]);
    return u;
  };
  return u;
})();
