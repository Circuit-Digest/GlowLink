/*
 * app.js
 * GlowLink web dashboard: controls the boards through the WLED JSON API
 *
 * GlowLink: Universal LED Controller
 *
 * Copyright (c) 2026 Dharagesh and Circuit Digest
 * https://github.com/Circuit-Digest/GlowLink
 * Licensed under the European Union Public Licence v1.2 (EUPL-1.2)
 */

/*
   ██████╗ ██╗      ██████╗ ██╗    ██╗██╗     ██╗███╗   ██╗██╗  ██╗
  ██╔════╝ ██║     ██╔═══██╗██║    ██║██║     ██║████╗  ██║██║ ██╔╝
  ██║  ███╗██║     ██║   ██║██║ █╗ ██║██║     ██║██╔██╗ ██║█████╔╝
  ██║   ██║██║     ██║   ██║██║███╗██║██║     ██║██║╚██╗██║██╔═██╗
  ╚██████╔╝███████╗╚██████╔╝╚███╔███╔╝███████╗██║██║ ╚████║██║  ██╗
   ╚═════╝ ╚══════╝ ╚═════╝  ╚══╝╚══╝ ╚══════╝╚═╝╚═╝  ╚═══╝╚═╝  ╚═╝
*/

// GlowLink (Universal LED Controller) dashboard (CircuitDigest). Talks to the boards only through the WLED JSON API.
'use strict';

/* ---------- helpers ---------- */
const $ = (sel, root = document) => root.querySelector(sel);
function el(tag, attrs = {}, ...kids) {
  const e = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs)) {
    if (v === undefined || v === null || v === false) continue;
    if (k === 'class') e.className = v;
    else if (k === 'style') e.style.cssText = v;
    else if (k.startsWith('on') && typeof v === 'function') e.addEventListener(k.slice(2), v);
    else e.setAttribute(k, v === true ? '' : v);
  }
  for (const k of kids.flat(Infinity)) if (k !== null && k !== undefined && k !== false) e.append(k instanceof Node ? k : document.createTextNode(String(k)));
  return e;                                    // names from boards and networks are inserted as text, never as HTML
}
const sleep = ms => new Promise(r => setTimeout(r, ms));
const fromHex = h => [1, 3, 5].map(i => parseInt(h.slice(i, i + 2), 16));
function lightCss(c) {                         // what the LEDs roughly look like, white channel mixed in
  const w = c[3] || 0;
  return `rgb(${Math.min(255, c[0] + w)}, ${Math.min(255, c[1] + w * .9)}, ${Math.min(255, c[2] + w * .75)})`;
}
function fill(r) { r.style.setProperty('--p', ((r.value - r.min) / (r.max - r.min) * 100) + '%'); }
function toast(msg) {
  const t = $('#toast'); t.textContent = msg; t.hidden = false;
  clearTimeout(toast.t); toast.t = setTimeout(() => { t.hidden = true; }, 3200);
}
const saved = {
  hosts() { try { return JSON.parse(localStorage.getItem('urgb.hosts') || '[]'); } catch (e) { return []; } },
  add(h) { try { const s = new Set(saved.hosts()); s.add(h); localStorage.setItem('urgb.hosts', JSON.stringify([...s])); } catch (e) { /* private mode */ } },
};
const cleanHost = h => h.trim().replace(/^https?:\/\//, '').replace(/\/.*$/, '');
const pct = v => Math.round(v / 2.55) + '%';
// Wi-Fi: the measured RSSI in dBm (WLED's "signal" % is only a linear map of it, -100 dBm = 0 %, -50 dBm = 100 %)
const dbm = r => `${String(r).replace('-', '−')} dBm`;
const rssiWord = r => r >= -60 ? 'strong' : r >= -70 ? 'good' : r >= -80 ? 'weak' : 'very weak';
const onWifi = i => !!(i && i.ip && i.ip !== '0.0.0.0');

async function api(host, path, body, timeout = 8000) {
  const ctl = new AbortController();
  const timer = setTimeout(() => ctl.abort(), timeout);
  const opt = { signal: ctl.signal };
  if (body !== undefined) Object.assign(opt, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) });
  try {
    const r = await fetch(`http://${host}${path}`, opt);
    if (!r.ok) throw new Error(`HTTP ${r.status}`);
    return await r.json();
  } finally { clearTimeout(timer); }
}

// one request in flight per key; while it runs only the newest value is kept (smooth sliders)
const queue = new Map();
function send(path, body, key) {
  const host = app.host;
  const k = `${host}|${key}`;
  const q = queue.get(k);
  if (q) { q.next = body; return; }
  const entry = { next: null };
  queue.set(k, entry);
  (async function run(b) {
    try { await api(host, path, b); } catch (e) { toast('The board did not answer'); }
    if (entry.next !== null) { const n = entry.next; entry.next = null; run(n); } else queue.delete(k);
  })(body);
}
const stateCmd = (obj, key) => send('/json/state', obj, 'state:' + key);
const segCmd = (id, obj, key) => send('/json/state', { seg: [Object.assign({ id }, obj)] }, `seg${id}:${key}`);
const cfgCmd = (obj, key) => send('/json/cfg', obj, 'cfg:' + key);

/* ---------- app state ---------- */
const app = {
  boards: new Map(),   // host -> { host, info, online }
  host: null, data: null, fxdata: [], presets: {}, cfg: null,
  ws: null, tab: 'lights', sub: 'wifi', busy: new Set(), poll: null, shownFx: {}, shownDim: {}, wheels: {}, paused: false,
};
const S = () => app.data.state;
const I = () => app.data.info;
const SUBS = [['wifi', 'Wi-Fi'], ['leds', 'LED outputs'], ['link', 'RS-485 link'], ['voice', 'Voice assistants'], ['board', 'Board']];

/* ---------- boards ---------- */
async function probe(host) {
  const b = app.boards.get(host) || { host, info: null, online: false };
  try { b.info = await api(host, '/json/info'); b.online = true; } catch (e) { b.online = false; }
  app.boards.set(host, b);
  return b;
}

async function discover() {
  const hosts = new Set(saved.hosts());
  if (location.protocol.startsWith('http') && location.host) hosts.add(location.host);
  const q = new URLSearchParams(location.search).get('host');          // ?host=192.168.0.16 (development)
  if (q) hosts.add(cleanHost(q));
  for (const h of [...hosts]) {
    try { for (const n of (await api(h, '/json/nodes')).nodes || []) if (n.ip) hosts.add(n.ip); } catch (e) { /* offline */ }
  }
  await Promise.all([...hosts].map(probe));
  renderPicker();
  const first = app.boards.get(location.host)?.online ? location.host : [...app.boards.values()].find(b => b.online)?.host;
  if (first) select(first);
  else {
    $('#emptyMsg').textContent = hosts.size ? 'No board answered. Check the address and that this device is on the same network.' : 'Add a board with the + button to begin.';
    if (!hosts.size) $('#addForm').hidden = false;
  }
}

function renderPicker() {
  const sel = $('#boardSelect');
  sel.replaceChildren(...[...app.boards.values()].map(b => {
    const o = el('option', { value: b.host }, b.online ? b.info.name : `${b.host} (offline)`);
    if (b.host === app.host) o.selected = true;
    return o;
  }));
  const cur = app.boards.get(app.host);
  $('#boardDot').className = 'dot' + (cur && cur.online ? ' on' : '');
}

async function select(host, attempt = 1) {
  app.host = host;
  renderPicker();
  try {
    const [data, fxdata, presets, cfg] = await Promise.all([
      api(host, '/json'),
      api(host, '/json/fxdata').catch(() => []),
      api(host, '/presets.json').catch(() => ({})),
      api(host, '/json/cfg').catch(() => null),
    ]);
    Object.assign(app, { data, fxdata, presets, cfg });
  } catch (e) {
    if (host !== app.host) return;
    if (attempt < 3) { setTimeout(() => host === app.host && select(host, attempt + 1), 1500); return; }   // boards can be busy for a moment
    $('#hero').hidden = true; $('#tabs').hidden = true; $('#notice').hidden = true;
    $('#view').replaceChildren(el('div', { class: 'empty' }, el('p', {}, 'This board did not answer.'),
      el('button', { type: 'button', class: 'btn ghost', onclick: () => select(host) }, 'Try again')));
    return;
  }
  $('#hero').hidden = false; $('#tabs').hidden = false;
  renderHero(); renderView(); openSocket(host);
  clearInterval(app.poll);
  app.poll = setInterval(pollInfo, 2500);      // mic level, RS-485 counters, uptime
}

/* ---------- live updates ---------- */
function openSocket(host) {
  if (app.ws) { app.ws.onclose = null; app.ws.close(); }
  let ws;
  try { ws = new WebSocket(`ws://${host}/ws`); } catch (e) { return; }
  app.ws = ws;
  ws.onmessage = ev => {
    if (host !== app.host || app.paused) return;
    let m; try { m = JSON.parse(ev.data); } catch (e) { return; }
    if (m.info) app.data.info = m.info;
    if (m.state) { app.data.state = m.state; liveState(); }
    if (m.info) liveInfo();
  };
  ws.onclose = () => { if (host === app.host && !app.paused) setTimeout(() => host === app.host && openSocket(host), 3000); };
}
async function pollInfo() {
  if (!app.host || document.hidden || app.paused) return;
  try { app.data.info = await api(app.host, '/json/info'); liveInfo(); } catch (e) { /* keep last */ }
}

/* ---------- restarts and waiting for the board ---------- */
function overlay(msg, actions) {
  const o = $('#overlay');
  if (msg === null) { o.hidden = true; return; }
  $('#overlayMsg').textContent = msg;
  o.querySelector('.spinner').hidden = !!actions;
  o.querySelector('.row')?.remove();
  if (actions) o.querySelector('.overlay-box').append(el('div', { class: 'row', style: 'justify-content:center;margin-top:16px' }, actions));
  o.hidden = false;
}
async function waitForBoard(msg, { reboot = false, timeout = 40000, lost } = {}) {
  const host = app.host;
  app.paused = true;
  if (app.ws) { app.ws.onclose = null; app.ws.close(); }
  overlay(msg);
  if (reboot) { try { await api(host, '/json/state', { rb: true }, 4000); } catch (e) { /* it may drop the reply */ } }
  await sleep(5000);
  const until = Date.now() + timeout;
  while (Date.now() < until) {
    try { await api(host, '/json/info', undefined, 2500); app.paused = false; overlay(null); await probe(host); select(host); return true; }
    catch (e) { await sleep(1500); }
  }
  app.paused = false;
  overlay(lost || 'The board has not answered yet. It may still be starting.', [
    el('button', { type: 'button', class: 'btn', onclick: () => { overlay(null); select(host); } }, 'Try again'),
    el('button', { type: 'button', class: 'btn ghost', onclick: () => overlay(null) }, 'Close')]);
  return false;
}

/* ---------- reusable controls ---------- */
function range(id, min, max, value, onChange, { commit = false } = {}) {
  const r = el('input', { type: 'range', min, max, 'data-live': id });
  r.value = value; fill(r);
  r.addEventListener('pointerdown', () => app.busy.add(id));
  const done = () => app.busy.delete(id);
  r.addEventListener('pointerup', done); r.addEventListener('pointercancel', done); r.addEventListener('blur', done);
  r.addEventListener('input', () => { fill(r); if (r._b) r._b.textContent = r._fmt(+r.value); if (!commit) onChange(+r.value); });
  if (commit) r.addEventListener('change', () => onChange(+r.value));   // config values: write once on release
  return r;
}
function field(label, id, min, max, value, onChange, opts = {}) {
  const fmt = opts.fmt || (v => v);
  const b = el('b', {}, fmt(value));
  const r = range(id, min, max, value, onChange, opts);
  r._b = b; r._fmt = fmt; r.setAttribute('aria-label', label);
  return el('div', { class: 'field' }, el('div', { class: 'lab' }, el('span', {}, label), b), r);
}
function labelled(label, control, hint) {     // a div, not a <label>: a label around buttons would "click" the first one
  if (/^(INPUT|SELECT)$/.test(control.tagName) && !control.hasAttribute('aria-label')) control.setAttribute('aria-label', label);
  return el('div', { class: 'field' }, el('div', { class: 'lab' }, el('span', {}, label)), control, hint ? el('div', { class: 'hint' }, hint) : null);
}
function toggle(id, label, checked, onChange) {
  const i = el('input', { type: 'checkbox', role: 'switch', 'data-live': id, 'aria-label': label });
  i.checked = !!checked;
  i.addEventListener('change', () => onChange(i.checked));
  return el('label', { class: 'switch' }, i, el('span'));
}
function segmented(options, current, onPick, label) {
  const box = el('div', { class: 'seg-ctl', role: 'group', 'aria-label': label });
  for (const [val, text] of options) {
    box.append(el('button', { type: 'button', 'aria-pressed': String(val === current), onclick: ev => {
      box.querySelectorAll('button').forEach(b => b.setAttribute('aria-pressed', 'false'));
      ev.currentTarget.setAttribute('aria-pressed', 'true');
      box.value = val;
      onPick(val);
    } }, text));
  }
  box.value = current;
  return box;
}
function choice(options, current, label) {
  const list = options.some(([v]) => v === current) ? options : [[current, `Other (${current})`], ...options];
  return el('select', { 'aria-label': label }, list.map(([v, t]) => { const o = el('option', { value: v }, t); if (v === current) o.selected = true; return o; }));
}
const head = (title, sub, right) => el('div', { class: 'head' }, el('div', { class: 'txt' }, el('h2', {}, title), sub ? el('p', { class: 'muted' }, sub) : null), right || null);
const card = (...kids) => el('section', { class: 'card' }, kids);
function setLive(id, value) {
  if (app.busy.has(id)) return;
  const c = document.querySelector(`[data-live="${CSS.escape(id)}"]`);
  if (!c) return;
  if (c.type === 'checkbox') c.checked = !!value;
  else { c.value = value; if (c.type === 'range') { fill(c); if (c._b) c._b.textContent = c._fmt(+value); } }
}
function signalBars(rssi) {
  const n = rssi >= -60 ? 4 : rssi >= -70 ? 3 : rssi >= -80 ? 2 : 1;
  return el('span', { class: 'bars', 'aria-label': `${rssiWord(rssi)} signal` }, [5, 8, 11, 14].map((h, k) => el('i', { class: k < n ? 'on' : '', style: `height:${h}px` })));
}

/* ---------- effects metadata ---------- */
function fxMeta(i) {                     // "sliders;colors;palette;flags;defaults" (WLED fxdata)
  const parts = (app.fxdata[i] || '').split(';');
  const sl = (parts[0] || '').split(',');
  const flags = parts[3] || '';
  const name = (s, dflt) => (s === '!' ? dflt : s);
  return {
    speed: i === 0 ? null : (sl[0] ? name(sl[0], 'Speed') : (parts[0] === '' ? 'Speed' : null)),
    intensity: i === 0 ? null : (sl[1] ? name(sl[1], 'Intensity') : (parts[0] === '' ? 'Intensity' : null)),
    audio: /[vf]/.test(flags),
    oneD: i === 0 || flags === '' || flags.includes('1'),   // empty flags = 1D only (as in WLED's own UI)
    single: i === 0 || flags.includes('0'),                 // 0 = works on one light (the PWM/analog output)
    colors: i !== 0 && (parts[1] || '') !== '',             // the effect draws with the segment colors
    pal: i !== 0 && (parts.length < 3 || parts[2] !== ''),  // the effect draws from a palette
    defPal: /(^|,)pal=/.test(parts[4] || ''),               // the effect brings its own palette (e.g. Fire 2012)
  };
}
// Choosing an effect loads its own defaults; without a palette of its own it gets "Default", i.e. the selected color
const fxCmd = i => Object.assign({ fx: i, fxdef: true }, fxMeta(i).defPal ? {} : { pal: 0 });
function effectList(pixels) {
  return app.data.effects.map((n, i) => [n, i])
    .filter(([n, i]) => n && n !== 'RSVD' && n !== '-' && (pixels ? fxMeta(i).oneD : fxMeta(i).single))
    .sort((a, b) => a[1] === 0 ? -1 : b[1] === 0 ? 1 : a[0].localeCompare(b[0]));
}

/* ---------- hero ---------- */
function renderHero() {
  $('#powerBtn').onclick = () => stateCmd({ on: !S().on }, 'on');
  const r = $('#briRange');
  if (!r._init) {
    r._init = true;
    r.addEventListener('pointerdown', () => app.busy.add('bri'));
    r.addEventListener('pointerup', () => app.busy.delete('bri'));
    r.addEventListener('input', () => { fill(r); $('#briVal').textContent = pct(+r.value); stateCmd({ bri: +r.value }, 'bri'); });
  }
  liveState(); liveInfo();
}
function heroStatus() {
  const i = I(), rs = i.rs485, online = onWifi(i);
  return [
    el('span', {}, el('span', { class: 'dot ' + (online ? 'on' : 'warn') }), online ? 'Online' : 'Access point only'),
    online && i.wifi ? el('span', {}, `Wi-Fi ${dbm(i.wifi.rssi)}`) : null,
    rs ? el('span', {}, `RS-485 ${rs.sending ? 'transmitting' : rs.receiving ? 'receiving' : 'idle'}`) : null,
    i.sinric && i.sinric.connected ? el('span', {}, 'Voice ready') : null,
  ];
}
function renderNotice() {
  const n = $('#notice'), show = !onWifi(I());
  if (n.hidden === !show) return;                // rebuild only when it changes
  n.hidden = !show;
  if (show) n.replaceChildren(el('span', {}, 'This board is not on a Wi-Fi network yet; you are connected to its access point.'), el('span', { class: 'grow' }),
    el('button', { type: 'button', class: 'btn small', onclick: () => { go('settings', 'wifi'); window.scrollTo({ top: 0, behavior: 'smooth' }); } }, 'Set up Wi-Fi'));
}

/* ---------- views ---------- */
function needCfg() {                   // settings need /json/cfg; if the first load missed it (busy board), fetch it now
  if (app.cfg || needCfg.busy) return;
  needCfg.busy = true;
  api(app.host, '/json/cfg').then(c => { app.cfg = c; renderView(); }, () => {}).finally(() => { needCfg.busy = false; });
}
async function refreshCfg() { app.cfg = await api(app.host, '/json/cfg').catch(() => app.cfg); }
function go(tab, sub) {
  app.tab = tab; if (sub) app.sub = sub;
  history.replaceState(null, '', '#' + (tab === 'settings' ? `settings/${app.sub}` : tab));
  renderView();
}
function renderView() {
  if (app.tab === 'settings' || app.tab === 'sound') needCfg();
  document.querySelectorAll('#tabs button').forEach(b => b.setAttribute('aria-selected', String(b.dataset.tab === app.tab)));
  const views = { lights: lightsView, presets: presetsView, sound: soundView, settings: settingsView };
  app.wheels = {};
  $('#view').replaceChildren(views[app.tab]());
  renderNotice(); liveState(); liveInfo();
}

const QUICK = [['Warm white', '#FFC48A'], ['White', '#FFFFFF'], ['Red', '#FF0000'], ['Orange', '#FF5A00'], ['Amber', '#FFB000'],
  ['Green', '#00FF40'], ['Cyan', '#00E5FF'], ['Blue', '#0033FF'], ['Purple', '#8A00FF'], ['Pink', '#FF00A0']];

/* ---------- color wheel: hue around the circle (red at the top), saturation from the white centre outwards ---------- */
function hsv2rgb(h, s, v = 1) {
  const f = n => { const k = (n + h / 60) % 6; return v - v * s * Math.max(0, Math.min(k, 4 - k, 1)); };
  return [f(5), f(3), f(1)].map(x => Math.round(x * 255));
}
function rgb2hsv(c) {
  const [r, g, b] = [c[0] / 255, c[1] / 255, c[2] / 255], mx = Math.max(r, g, b), d = mx - Math.min(r, g, b);
  let h = 0;
  if (d) { h = mx === r ? ((g - b) / d) % 6 : mx === g ? (b - r) / d + 2 : (r - g) / d + 4; h *= 60; if (h < 0) h += 360; }
  return [h, mx ? d / mx : 0, mx];
}
const WHEEL = 168;                                 // CSS pixels
function wheelImage() {                            // drawn once, then copied into every wheel
  if (wheelImage.c) return wheelImage.c;
  const px = WHEEL * Math.min(2, Math.max(1, Math.round(window.devicePixelRatio || 1))), R = px / 2;
  const c = document.createElement('canvas'); c.width = c.height = px;
  const ctx = c.getContext('2d'), img = ctx.createImageData(px, px);
  for (let y = 0; y < px; y++) for (let x = 0; x < px; x++) {
    const dx = x + .5 - R, dy = y + .5 - R, dist = Math.hypot(dx, dy), o = (y * px + x) * 4;
    const alpha = Math.max(0, Math.min(1, R - dist));          // 1 px anti-aliased edge
    if (!alpha) continue;
    const [r, g, b] = hsv2rgb((Math.atan2(dx, -dy) * 180 / Math.PI + 360) % 360, Math.min(1, dist / R));
    img.data[o] = r; img.data[o + 1] = g; img.data[o + 2] = b; img.data[o + 3] = alpha * 255;
  }
  ctx.putImageData(img, 0, 0);
  return (wheelImage.c = c);
}
function colorWheel(id, rgb, onPick) {
  const src = wheelImage();
  const cv = el('canvas', { width: src.width, height: src.height, 'aria-hidden': 'true' });
  cv.getContext('2d').drawImage(src, 0, 0);
  const knob = el('span', { class: 'knob' });
  const w = el('div', { class: 'wheel', style: `--s:${WHEEL}px`, tabindex: 0, role: 'slider', 'aria-label': 'Color wheel. Arrow keys change hue and saturation.' }, cv, knob);
  let hs = [0, 0];
  const place = (h, s) => {
    hs = [h, s];
    const a = h * Math.PI / 180, r = s * (WHEEL / 2 - 2);
    knob.style.left = (WHEEL / 2 + r * Math.sin(a)) + 'px';
    knob.style.top = (WHEEL / 2 - r * Math.cos(a)) + 'px';
    knob.style.setProperty('--c', `rgb(${hsv2rgb(h, s).join(',')})`);
    w.setAttribute('aria-valuetext', `hue ${Math.round(h)} degrees, saturation ${Math.round(s * 100)} percent`);
  };
  const pick = (h, s) => { place(h, s); onPick(hsv2rgb(h, s)); };
  const fromEvent = e => {
    const b = cv.getBoundingClientRect(), dx = e.clientX - b.left - b.width / 2, dy = e.clientY - b.top - b.height / 2;
    pick((Math.atan2(dx, -dy) * 180 / Math.PI + 360) % 360, Math.min(1, Math.hypot(dx, dy) / (b.width / 2)));
  };
  w.addEventListener('pointerdown', e => { app.busy.add(id); w.setPointerCapture(e.pointerId); fromEvent(e); });
  w.addEventListener('pointermove', e => { if (w.hasPointerCapture(e.pointerId)) fromEvent(e); });
  const done = () => app.busy.delete(id);
  w.addEventListener('pointerup', done); w.addEventListener('pointercancel', done);
  w.addEventListener('keydown', e => {
    const step = { ArrowLeft: [-10, 0], ArrowRight: [10, 0], ArrowUp: [0, .1], ArrowDown: [0, -.1] }[e.key];
    if (!step) return;
    e.preventDefault();
    pick((hs[0] + step[0] + 360) % 360, Math.max(0, Math.min(1, hs[1] + step[1])));
  });
  w.set = c => { if (!app.busy.has(id)) { const [h, s] = rgb2hsv(c); place(h, s); } };
  w.set(rgb);
  return w;
}

function outputCard(seg) {
  const pixels = seg.len > 1;
  const name = seg.n || (pixels ? 'Addressable strip' : 'Analog strip');
  const c0 = (seg.col && seg.col[0]) || [255, 255, 255, 0];
  const setColor = rgb => {
    const now = S().seg.find(x => x.id === seg.id) || seg;
    const cur = (now.col || [c0])[0] || c0;
    const cmd = { col: [[...rgb, cur[3] || 0]] };
    if (now.pal && fxMeta(now.fx).colors) cmd.pal = 0;      // a palette would hide the new color (e.g. Breathe)
    segCmd(seg.id, cmd, 'col');
  };
  const wheel = colorWheel(`col${seg.id}`, c0, setColor);
  app.wheels[seg.id] = wheel;
  const swatches = el('div', { class: 'swatches', role: 'group', 'aria-label': 'Quick colors' },
    QUICK.map(([t, h]) => el('button', { type: 'button', class: 'sw', style: `--c:${h}`, title: t, 'aria-label': t, onclick: () => { const c = fromHex(h); wheel.set(c); setColor(c); } })));

  // only effects made for this LED type (the board's effect guard switches anything else to Solid)
  const fx = el('select', { 'data-live': `fx${seg.id}`, 'aria-label': 'Effect' },
    effectList(pixels).map(([n, i]) => { const o = el('option', { value: i }, (fxMeta(i).audio ? '♪ ' : '') + n); if (i === seg.fx) o.selected = true; return o; }));
  fx.addEventListener('change', () => segCmd(seg.id, fxCmd(+fx.value), 'fx'));
  const m = fxMeta(seg.fx);
  app.shownFx[seg.id] = seg.fx;

  const kids = [
    el('div', { class: 'head' },
      el('div', { class: 'glow', id: `glow${seg.id}` }),
      el('div', { class: 'txt' }, el('h2', {}, name), el('p', { class: 'muted' }, pixels ? `${seg.len} pixels` : (seg.lc & 2 ? 'RGBW · PWM' : 'RGB · PWM'))),
      toggle(`son${seg.id}`, `${name} on or off`, seg.on, v => segCmd(seg.id, { on: v }, 'on'))),
    el('div', { class: 'picker-row' }, wheel, swatches),
  ];
  // brightness lives in one place (the master slider); if another app dimmed this output, offer a way back
  app.shownDim[seg.id] = seg.bri < 255;
  if (seg.bri < 255) kids.push(el('div', { class: 'line' }, el('span', { class: 'muted' }, `Dimmed to ${pct(seg.bri)} by another app.`),
    el('button', { type: 'button', class: 'link', onclick: () => segCmd(seg.id, { bri: 255 }, 'bri') }, 'Reset to 100%')));
  if (seg.lc & 2) kids.push(field('White channel', `w${seg.id}`, 0, 255, c0[3] || 0, v => {
    const c = ((S().seg.find(x => x.id === seg.id) || seg).col || [c0])[0] || c0;
    segCmd(seg.id, { col: [[c[0], c[1], c[2], v]] }, 'w');
  }, { fmt: pct }));
  kids.push(el('div', { class: 'rule' }));
  kids.push(labelled('Effect', fx));
  if (pixels && m.pal) {
    const pal = el('select', { 'data-live': `pal${seg.id}`, 'aria-label': 'Palette' },
      app.data.palettes.map((n, i) => { const o = el('option', { value: i }, i === 0 ? 'Default (selected color)' : n); if (i === seg.pal) o.selected = true; return o; }));
    pal.addEventListener('change', () => segCmd(seg.id, { pal: +pal.value }, 'pal'));
    kids.push(labelled('Palette', pal));
  }
  const params = [];
  if (m.speed) params.push(field(m.speed, `sx${seg.id}`, 0, 255, seg.sx, v => segCmd(seg.id, { sx: v }, 'sx')));
  if (m.intensity) params.push(field(m.intensity, `ix${seg.id}`, 0, 255, seg.ix, v => segCmd(seg.id, { ix: v }, 'ix')));
  if (params.length) kids.push(el('div', { class: 'two' }, params));
  return card(kids);
}

function lightsView() {
  return el('div', { class: 'grid' }, S().seg.filter(s => s.stop > s.start).map(outputCard));
}

function presetsView() {
  const list = Object.entries(app.presets).filter(([id, p]) => +id > 0 && p && p.n).sort((a, b) => +a[0] - +b[0]);
  const name = el('input', { type: 'text', placeholder: 'Name for the current look', maxlength: 32, 'aria-label': 'Preset name' });
  const save = el('button', { type: 'button', class: 'btn', onclick: async () => {
    const n = name.value.trim();
    if (!n) { name.focus(); return; }
    const used = Object.keys(app.presets).map(Number);
    let id = 1; while (used.includes(id) && id < 250) id++;
    try {
      await api(app.host, '/json/state', { psave: id, n, ib: true, sb: true });
      setTimeout(async () => { app.presets = await api(app.host, '/presets.json').catch(() => app.presets); renderView(); toast(`Saved "${n}"`); }, 700);
    } catch (e) { toast('Saving failed'); }
  } }, 'Save');
  return el('div', { class: 'stack' },
    card(head('Presets', 'Saved looks. Boards on the RS-485 link follow along.'),
      list.length ? el('div', { class: 'tiles' }, list.map(([id, p]) =>
        el('button', { type: 'button', class: 'tile', 'data-ps': id, onclick: () => stateCmd({ ps: +id }, 'ps') }, p.n, el('small', {}, `Preset ${id}`))))
        : el('p', { class: 'muted' }, 'No presets yet. Set up the lights, then save the look below.'),
      el('div', { class: 'rule' }),
      labelled('Save the current look', el('div', { class: 'row' }, name, save))));
}

function soundView() {
  const conf = (app.cfg && app.cfg.um && app.cfg.um.AudioReactive && app.cfg.um.AudioReactive.config) || {};
  const ar = S().AudioReactive;
  const pixelSeg = S().seg.find(s => s.len > 1) || S().seg[0];
  const audioFx = effectList(!!pixelSeg && pixelSeg.len > 1).filter(([, i]) => fxMeta(i).audio);
  return el('div', { class: 'grid' },
    card(head('Microphone', 'On-board I2S MEMS microphone', toggle('aron', 'Sound reactive on or off', ar && ar.on, v => stateCmd({ AudioReactive: { enabled: v } }, 'ar'))),
      el('div', { class: 'field' }, el('div', { class: 'lab' }, el('span', {}, 'Input level'), el('b', { id: 'micVal' }, '-')), el('div', { class: 'meter' }, el('i', { id: 'micBar' }))),
      field('Gain', 'gain', 1, 255, conf.gain ?? 60, v => cfgCmd({ um: { AudioReactive: { config: { gain: v } } } }, 'gain'), { commit: true }),
      field('Noise gate', 'squelch', 0, 255, conf.squelch ?? 10, v => cfgCmd({ um: { AudioReactive: { config: { squelch: v } } } }, 'squelch'), { commit: true }),
      labelled('AGC (automatic gain control)', segmented([[0, 'Off'], [1, 'Normal'], [2, 'Vivid'], [3, 'Lazy']], conf.AGC ?? 0, v => cfgCmd({ um: { AudioReactive: { config: { AGC: v } } } }, 'agc'), 'Automatic gain control'))),
    card(head('Sound-reactive effects', `On the ${pixelSeg && pixelSeg.len > 1 ? 'addressable' : 'analog'} strip; picking one switches the microphone on.`),
      el('div', { class: 'pills' }, audioFx.map(([n, i]) => el('button', { type: 'button', class: 'pill' + (pixelSeg && pixelSeg.fx === i ? ' active' : ''), onclick: ev => {
        document.querySelectorAll('.pills .pill').forEach(p => p.classList.remove('active'));
        ev.currentTarget.classList.add('active');
        send('/json/state', { AudioReactive: { enabled: true }, seg: [Object.assign({ id: pixelSeg.id }, fxCmd(i))] }, 'soundfx');
      } }, n)))));
}

/* ---------- settings ---------- */
function settingsView() {
  const nav = el('nav', { class: 'subnav', 'aria-label': 'Settings sections' },
    SUBS.map(([k, t]) => el('button', { type: 'button', 'aria-current': String(k === app.sub), onclick: () => go('settings', k) }, t)));
  let body;
  if (!app.cfg) body = el('p', { class: 'empty' }, 'Loading settings…');
  else body = ({ wifi: wifiSection, leds: ledsSection, link: linkSection, voice: voiceSection, board: boardSection }[app.sub] || wifiSection)();
  return el('div', { class: 'settings' }, nav, el('div', { class: 'stack' }, body));
}

// Follows a join started with POST /glowlink/join. From the access point, the board keeps the access point open after
// connecting, so this page can show the new address; "Done" then closes it. On failure the access point stays up.
async function joinFlow(s, fromLan) {
  const host = app.host, mdns = app.cfg && app.cfg.id ? app.cfg.id.mdns : null;
  app.paused = true;
  if (app.ws) { app.ws.onclose = null; app.ws.close(); }
  overlay(`Connecting to "${s}"…`);
  let info = null, st = null;
  const until = Date.now() + 55000;
  while (Date.now() < until) {
    await sleep(1500);
    try { info = await api(host, '/json/info', undefined, 2500); } catch (e) { continue; }   // the phone may reconnect meanwhile
    st = info.glowlink && info.glowlink.join;
    if ((st === 'connected' && onWifi(info)) || st === 'failed') break;
  }
  app.paused = false;
  const back = (label = 'Back') => el('button', { type: 'button', class: 'btn ghost', onclick: () => { overlay(null); select(host); } }, label);
  if (st === 'connected' && info && onWifi(info)) {
    const url = `http://${info.ip}`, alt = mdns ? ` (or http://${mdns}.local)` : '';
    if (fromLan) { overlay(`Connected to "${s}". The board's address is ${url}${alt}.`, [back('Close')]); return; }
    overlay(`Connected to "${s}". The board's address is ${url}${alt}. Choose Done, switch this device back to "${s}", then open that address.`, [
      el('button', { type: 'button', class: 'btn', onclick: async () => {
        try { await api(host, '/glowlink/join?done=1', {}, 3000); } catch (e) { /* the access point is closing */ }
        overlay(`The board's access point is closed. Switch this device to "${s}" and open ${url}.`, [el('a', { class: 'btn', href: url }, `Open ${url}`)]);
      } }, 'Done')]);
  } else if (st === 'failed') {
    overlay(`Could not connect to "${s}". Check the network name and password, then try again. The access point stays on.`, [back()]);
  } else {
    overlay(fromLan ? `The board left this network. If it joined "${s}", connect this device to that network and open ${mdns ? `http://${mdns}.local` : 'the board'}.`
                    : `No answer from the board. Reconnect this device to the board's access point and try again.`, [back()]);
  }
}

function wifiSection() {
  const i = I(), nw = (app.cfg.nw && app.cfg.nw.ins && app.cfg.nw.ins[0]) || {}, ap = app.cfg.ap || {};
  const mdns = app.cfg.id && app.cfg.id.mdns;
  const online = onWifi(i);
  const ssid = el('input', { type: 'text', maxlength: 32, placeholder: 'SSID', autocomplete: 'off', 'aria-label': 'Network name (SSID)' });
  const psk = el('input', { type: 'password', maxlength: 64, placeholder: 'Password', autocomplete: 'new-password', 'aria-label': 'Wi-Fi password' });
  const nets = el('div', { class: 'nets', hidden: true });
  const scanNote = el('p', { class: 'muted', hidden: true }, 'This device may lose the connection for a few seconds while the board scans.');
  const scanBtn = el('button', { type: 'button', class: 'btn ghost', onclick: () => loadNets(true) }, 'Scan again');
  // The board keeps the last scan (made while no phone was connected), so the list shows without disturbing this
  // connection; only "Scan again" starts a new scan.
  async function loadNets(rescan) {
    scanBtn.disabled = true; scanBtn.textContent = 'Scanning…';
    if (rescan && !online) scanNote.hidden = false;
    let ask = rescan, r = null;
    for (let k = 0; k < 15; k++) {
      try { r = await api(app.host, '/glowlink/networks' + (ask ? '?scan=1' : ''), undefined, 3000); ask = false; }
      catch (e) { r = null; }                                  // the phone may drop off the access point during a scan
      if (r && !r.scanning) { if (r.age >= 0) break; ask = true; }   // nothing cached yet: ask for a scan
      await sleep(1500);
    }
    scanBtn.disabled = false; scanBtn.textContent = 'Scan again'; scanNote.hidden = true;
    const list = (r && r.networks ? r.networks : []).slice().sort((a, b) => b.rssi - a.rssi);
    nets.replaceChildren(...(list.length ? list.map(n => el('button', { type: 'button', class: 'net', onclick: ev => {
      nets.querySelectorAll('.net').forEach(b => b.setAttribute('aria-pressed', 'false'));
      ev.currentTarget.setAttribute('aria-pressed', 'true');
      ssid.value = n.ssid; psk.value = ''; psk.focus();
    } }, signalBars(n.rssi), el('span', { class: 'name' }, n.ssid), el('small', {}, n.enc ? 'secured' : 'open'))) : [el('p', { class: 'muted', style: 'padding:12px 14px' }, 'No networks found.')]));
    nets.hidden = false;
  }
  const join = el('button', { type: 'button', class: 'btn', onclick: async () => {
    const s = ssid.value.trim(), p = psk.value;
    if (!s) { ssid.focus(); return; }
    if (p && (p.length < 8 || p.length > 63)) { toast('Wi-Fi passwords have 8 to 63 characters'); psk.focus(); return; }
    try {
      const entry = { ssid: s, bssid: '000000000000' };      // all zeros: not locked to one access point
      if (p) entry.psk = p;
      await api(app.host, '/json/cfg', { nw: { ins: [entry] } });
      psk.value = '';
      await sleep(800);                                        // saved by the board's main loop
      await api(app.host, '/glowlink/join', {});
    } catch (e) { toast('Saving failed'); return; }
    joinFlow(s, online);
  } }, 'Connect');

  const apName = el('input', { type: 'text', maxlength: 32, value: ap.ssid || '', 'aria-label': 'Access point name (SSID)' });
  const apPass = el('input', { type: 'password', maxlength: 63, placeholder: ap.pskl ? 'Unchanged' : 'At least 8 characters', autocomplete: 'new-password', 'aria-label': 'Access point password' });
  const apWhen = segmented([[0, 'No Wi-Fi at boot'], [1, 'Wi-Fi lost'], [2, 'Always'], [3, 'Never']], ap.behav ?? 0, () => {}, 'Start the access point');
  const apSave = el('button', { type: 'button', class: 'btn ghost', onclick: async () => {
    const body = { ssid: apName.value.trim(), behav: apWhen.value };
    if (!body.ssid) { apName.focus(); return; }
    if (apPass.value) { if (apPass.value.length < 8) { toast('The access point password needs at least 8 characters'); apPass.focus(); return; } body.psk = apPass.value; }
    try { await api(app.host, '/json/cfg', { ap: body }); apPass.value = ''; await refreshCfg(); toast('Saved. Used the next time the access point starts.'); }
    catch (e) { toast('Saving failed'); }
  } }, 'Save');

  loadNets(false);
  return [
    card(head('Wi-Fi', online ? `Connected to "${nw.ssid || '?'}"` : 'Not connected'),
      online ? el('dl', { class: 'kv', id: 'wifiNow' }) : el('p', { class: 'muted' }, 'Pick your network below and connect.'),
      el('div', { class: 'rule' }),
      el('div', { class: 'line' }, el('div', { class: 'txt' }, el('b', {}, online ? 'Change network' : 'Join a network')), scanBtn),
      scanNote,
      nets,
      el('div', { class: 'two' }, labelled('Network name (SSID)', ssid), labelled('Password', psk, 'Leave empty to keep the saved password')),
      el('div', { class: 'row' }, join)),
    card(head('Access point', 'The board\'s own Wi-Fi network, for setup without a router. Address: 4.3.2.1'),
      el('div', { class: 'two' }, labelled('Network name (SSID)', apName), labelled('Password', apPass)),
      labelled('Start the access point', apWhen),
      el('div', { class: 'row' }, apSave)),
  ];
}

const CHIPS = [[22, 'WS2812B / WS2811 / WS2813 / WS2815 / SK6812 (RGB)'], [30, 'SK6812 / WS2814 (RGBW)'], [24, 'WS2811 at 400 kHz (older strips)'],
  [31, 'TM1814 (RGBW)'], [25, 'TM1829'], [27, 'APA106 / PL9823'], [23, 'GS8608'], [33, 'TM1914'], [26, 'UCS8903'], [29, 'UCS8904 (RGBW)'],
  [28, 'FW1906 (RGB + CCT)'], [32, 'WS2805 (RGB + CCT)'], [34, 'SM16825 (RGB + CCT)']];
const ORDERS = [[1, 'RGB'], [0, 'GRB'], [2, 'BRG'], [3, 'RBG'], [4, 'BGR'], [5, 'GBR']];
const isDigital = t => t >= 16 && t <= 39;
const isAnalog = t => t >= 41 && t <= 47;

function ledsSection() {
  const led = app.cfg.hw && app.cfg.hw.led;
  const ins = (led && led.ins) || [];
  const px = ins.find(b => isDigital(b.type)), pw = ins.find(b => isAnalog(b.type));
  const out = [];
  let count, chip, order, rev, limit, perLed, chans;
  if (px) {
    count = el('input', { type: 'number', min: 1, max: 2048, value: px.len, 'aria-label': 'Pixel count' });
    chip = choice(CHIPS, px.type, 'LED type');
    order = choice(ORDERS, px.order & 0x0F, 'Color order');
    rev = toggle('rev', 'Reverse direction', px.rev, () => {});
    limit = el('input', { type: 'number', min: 0, max: 65000, step: 50, value: px.maxpwr || 0, 'aria-label': 'Current limit in mA' });
    perLed = el('input', { type: 'number', min: 0, max: 255, value: px.ledma || 55, 'aria-label': 'Current per pixel in mA' });
    out.push(card(head('Addressable strip', `Data on GPIO${px.pin[0]} through the 5 V level shifter.`),
      el('div', { class: 'two' }, labelled('Pixel count', count), labelled('Color order', order, 'If red shows as another color, try the next order')),
      labelled('LED type', chip),
      el('div', { class: 'line' }, el('div', { class: 'txt' }, el('b', {}, 'Reverse direction'), el('span', { class: 'muted' }, 'Effects run from the far end')), rev),
      el('div', { class: 'rule' }),
      el('div', { class: 'two' }, labelled('Current limit (mA)', limit, 'Power supply rating; 0 disables the limiter'), labelled('Current per pixel (mA)', perLed, '55 mA suits 5 V WS2812B at full white'))));
  }
  if (pw) {
    chans = segmented([[43, 'RGB'], [44, 'RGBW']], pw.type === 43 ? 43 : 44, () => {}, 'Channels');
    out.push(card(head('Analog strip', `Low-side MOSFET PWM outputs on GPIO${pw.pin.join(', ')}.`), labelled('Channels', chans, 'RGBW adds the white channel on the fourth MOSFET')));
  }
  if (!out.length) return [card(head('LED outputs', 'No outputs are configured.'))];
  out.push(el('div', { class: 'row' }, el('button', { type: 'button', class: 'btn', onclick: async () => {
    const fresh = await api(app.host, '/json/cfg').catch(() => null);
    if (!fresh) { toast('The board did not answer'); return; }
    const list = fresh.hw.led.ins.map(b => Object.assign({}, b));
    const p = list.find(b => isDigital(b.type)), w = list.find(b => isAnalog(b.type));
    if (p) {
      const n = Math.round(+count.value);
      if (!(n >= 1 && n <= 2048)) { toast('Pixels: 1 to 2048'); count.focus(); return; }
      Object.assign(p, { len: n, type: +chip.value, order: (p.order & 0xF0) | +order.value, rev: rev.querySelector('input').checked,
        maxpwr: Math.max(0, Math.round(+limit.value) || 0), ledma: Math.max(0, Math.min(255, Math.round(+perLed.value) || 0)) });
    }
    if (w) {
      const rgbw = chans.value === 44;
      w.type = rgbw ? 44 : 43;
      w.pin = rgbw ? [...w.pin.slice(0, 3), w.pin[3] ?? 41] : w.pin.slice(0, 3);   // W is GPIO41 on this board
      if (p) w.start = p.start + p.len;                     // the analog output sits right after the pixels
    }
    if (!confirm('Save the LED outputs and restart the board?')) return;
    try { await api(app.host, '/json/cfg', { hw: { led: { maxpwr: p ? p.maxpwr : fresh.hw.led.maxpwr, ins: list } } }); }
    catch (e) { toast('Saving failed'); return; }
    await sleep(1500);                                       // the board rebuilds its outputs and saves first
    waitForBoard('Restarting with the new LED setup…', { reboot: true });
  } }, 'Save and restart')));
  return out;
}

function linkSection() {
  if (!I().rs485) return [card(head('RS-485 link', 'This firmware has no RS-485 sync.'))];
  const role = app.cfg.um && app.cfg.um.RS485Sync ? app.cfg.um.RS485Sync.role : 0;
  const notes = ['Transmits while this board is on Wi-Fi; receives while it is offline.', 'Always transmits its lights to the bus.', 'Always follows the bus.', 'Transmits and receives. Use with care on busy buses.'];
  const note = el('p', { class: 'muted' }, notes[role] || notes[0]);
  return [
    card(head('RS-485 link', 'Boards on the bus copy the lights of the board on the network, even without Wi-Fi.'),
      labelled('Role', segmented([[0, 'Auto'], [1, 'Transmit'], [2, 'Receive'], [3, 'Both']], role, v => { note.textContent = notes[v]; cfgCmd({ um: { RS485Sync: { role: v } } }, 'role'); }, 'RS-485 role')),
      note),
    card(head('Link status'), el('div', { class: 'stats', id: 'rsStats' })),
  ];
}

function voiceSection() {
  const sp = app.cfg.um && app.cfg.um.SinricPro;
  if (!sp || !I().sinric) return [card(head('Voice assistants', 'This firmware has no voice module.'))];
  const stored = sp.credentials === 'stored on the board';
  const dev = el('input', { type: 'text', value: sp.deviceId || '', maxlength: 24, placeholder: '24 characters', autocomplete: 'off' });
  const fxd = el('input', { type: 'text', value: sp.fxDeviceId || '', maxlength: 24, placeholder: 'Optional', autocomplete: 'off' });
  const key = el('input', { type: 'text', maxlength: 36, placeholder: stored ? 'Stored on the board' : '36 characters', autocomplete: 'off' });
  const sec = el('input', { type: 'password', maxlength: 73, placeholder: stored ? 'Stored on the board' : '73 characters', autocomplete: 'new-password' });
  const save = el('button', { type: 'button', class: 'btn', onclick: async () => {
    const body = { enabled: true, deviceId: dev.value.trim(), fxDeviceId: fxd.value.trim() };
    if (key.value.trim()) body.appKey = key.value.trim();
    if (sec.value.trim()) body.appSecret = sec.value.trim();
    if (body.deviceId.length !== 24) { toast('The device ID has 24 characters'); dev.focus(); return; }
    if (body.fxDeviceId && body.fxDeviceId.length !== 24) { toast('The effects device ID has 24 characters'); fxd.focus(); return; }
    if (body.fxDeviceId && body.fxDeviceId === body.deviceId) { toast('Use a different device for effects'); fxd.focus(); return; }
    if (!stored && (!body.appKey || !body.appSecret)) { toast('Enter the app key and app secret'); return; }
    try {
      await api(app.host, '/json/cfg', { um: { SinricPro: body } });
      key.value = ''; sec.value = '';
      await refreshCfg();
      toast('Saved. Connecting to Sinric Pro…');
      setTimeout(pollInfo, 1500);
    } catch (e) { toast('Saving failed'); }
  } }, 'Save and connect');
  const forget = stored ? el('button', { type: 'button', class: 'btn ghost', onclick: async () => {
    if (!confirm('Remove the Sinric Pro keys from this board?')) return;
    try { await api(app.host, '/json/cfg', { um: { SinricPro: { enabled: false, forget: true } } }); await refreshCfg(); renderView(); toast('Keys removed'); }
    catch (e) { toast('Failed'); }
  } }, 'Forget keys') : null;
  return [
    card(head('Google Home and Alexa', 'Through Sinric Pro, a free cloud bridge for up to 3 devices.', toggle('vEnabled', 'Voice control on or off', sp.enabled, v => cfgCmd({ um: { SinricPro: { enabled: v } } }, 'sinric'))),
      el('div', { class: 'row', id: 'voiceStatus' }),
      el('div', { class: 'two' }, labelled('Light device ID', dev, 'A "Smart Light Bulb" in Sinric Pro'), labelled('Effects device ID', fxd, 'A device from a Power + Mode template')),
      el('div', { class: 'two' }, labelled('App key', key), labelled('App secret', sec)),
      el('div', { class: 'row' }, save, forget),
      el('details', { class: 'help' }, el('summary', {}, 'How to set it up'),
        el('ol', {},
          el('li', {}, 'Create a free account at ', el('a', { href: 'https://sinric.pro', target: '_blank', rel: 'noopener' }, 'sinric.pro'), '.'),
          el('li', {}, 'Add a "Smart Light Bulb" device named as you will say it, e.g. "Stage lights", and copy its ID into Light device ID.'),
          el('li', {}, 'For effects: under Device Templates, add a template with Power and Mode. Name the mode "Pattern" and add effect or preset names (Solid, Rainbow, Fire 2012, Breathe…). Add a device from it, e.g. "Stage effects", and copy its ID into Effects device ID.'),
          el('li', {}, 'Copy the App Key and App Secret from Credentials, then Save and connect.'),
          el('li', {}, 'In the Google Home app add "Sinric Pro" (Works with Google); for Alexa enable the Sinric Pro skill.'),
          el('li', {}, 'Say "Hey Google, turn the stage lights blue" or "Hey Google, set stage effects pattern to rainbow".')),
        el('p', { class: 'muted' }, 'Only the board on Wi-Fi connects to Sinric Pro; boards on the RS-485 cable follow it. Messages are signed but not encrypted on this firmware base. Siri needs Apple Home and is planned through a Home Assistant bridge.'))),
    card(head('Recent commands', 'What the assistants sent, newest first.'), el('ol', { class: 'log', id: 'voiceLog' })),
  ];
}

function boardSection() {
  const i = I();
  const name = el('input', { type: 'text', value: i.name, maxlength: 32, 'aria-label': 'Board name' });
  const rename = el('button', { type: 'button', class: 'btn ghost', onclick: async () => {
    const n = name.value.trim();
    if (!n) { name.focus(); return; }
    try { await api(app.host, '/json/cfg', { id: { name: n } }); await pollInfo(); await probe(app.host); renderPicker(); toast('Renamed'); }
    catch (e) { toast('Renaming failed'); }
  } }, 'Rename');

  const file = el('input', { type: 'file', accept: '.bin', hidden: true });
  const prog = el('div', { class: 'bar-prog', hidden: true }, el('i'));
  const pick = el('button', { type: 'button', class: 'btn ghost', onclick: () => file.click() }, 'Update firmware…');
  file.addEventListener('change', () => {
    const f = file.files[0];
    file.value = '';
    if (!f) return;
    if (!/\.bin$/i.test(f.name)) { toast('Choose a firmware .bin file'); return; }
    if (!confirm(`Install ${f.name} (${Math.round(f.size / 1024)} KB)? The board restarts when it is done.`)) return;
    const host = app.host, fd = new FormData(), x = new XMLHttpRequest();
    fd.append('update', f, f.name);
    x.open('POST', `http://${host}/update`);
    x.upload.onprogress = e => { if (e.lengthComputable) prog.firstChild.style.width = (e.loaded / e.total * 100) + '%'; };
    x.onload = () => {
      prog.hidden = true; pick.disabled = false;
      if (x.status === 200) waitForBoard('Firmware installed. Restarting…', { timeout: 60000 });
      else toast('Update failed: ' + (x.responseText.replace(/<[^>]*>/g, ' ').replace(/\s+/g, ' ').trim().slice(0, 120) || `HTTP ${x.status}`));
    };
    x.onerror = () => { prog.hidden = true; pick.disabled = false; toast('Update failed: the board did not answer'); };
    prog.hidden = false; prog.firstChild.style.width = '0'; pick.disabled = true;
    x.send(fd);
  });
  const restart = el('button', { type: 'button', class: 'btn danger', onclick: () => { if (confirm('Restart this board?')) waitForBoard('Restarting…', { reboot: true }); } }, 'Restart');

  return [
    card(head('Name', 'Shown in this dashboard, in the board list and on the network.'), el('div', { class: 'row' }, name, rename)),
    card(head('Firmware', `WLED ${i.ver} with the GlowLink modules · build ${i.release || i.arch}`),
      prog, file,
      el('div', { class: 'row' }, pick, restart),
      el('p', { class: 'muted' }, 'Use the .bin built for this board (urgb_n8_m2, urgb_n8_m1 or urgb_n4r2_m2). Low-level options not covered here are in the ',
        el('a', { href: `http://${app.host}/?wled`, target: '_blank', rel: 'noopener' }, 'WLED interface'), '.'),
      el('p', { class: 'muted' }, 'Open-source components: ', el('a', { href: 'https://github.com/wled/WLED', target: '_blank', rel: 'noopener' }, 'WLED'), ' (EUPL-1.2), Lato font (SIL OFL 1.1).')),
    card(head('Details'), el('dl', { class: 'kv', id: 'boardKv' })),
  ];
}

/* ---------- live refresh of what is on screen ---------- */
function liveState() {
  if (!app.data) return;
  const s = S();
  $('#powerBtn').setAttribute('aria-pressed', String(!!s.on));
  if (!app.busy.has('bri')) { const r = $('#briRange'); r.value = s.bri; fill(r); $('#briVal').textContent = pct(s.bri); }
  for (const seg of s.seg) {
    if (app.tab === 'lights' && app.busy.size === 0 && app.shownFx[seg.id] !== undefined &&
        (app.shownFx[seg.id] !== seg.fx || app.shownDim[seg.id] !== seg.bri < 255)) { renderView(); return; }
    const g = $(`#glow${seg.id}`);
    if (g && seg.col && seg.col[0]) { g.style.setProperty('--c', lightCss(seg.col[0])); g.classList.toggle('off', !(s.on && seg.on)); }
    setLive(`son${seg.id}`, seg.on); setLive(`sx${seg.id}`, seg.sx); setLive(`ix${seg.id}`, seg.ix);
    setLive(`fx${seg.id}`, seg.fx); setLive(`pal${seg.id}`, seg.pal);
    if (seg.col && seg.col[0]) { if (app.wheels[seg.id]) app.wheels[seg.id].set(seg.col[0]); setLive(`w${seg.id}`, seg.col[0][3] || 0); }
  }
  if (s.AudioReactive) setLive('aron', s.AudioReactive.on);
  document.querySelectorAll('.tile').forEach(t => t.classList.toggle('active', +t.dataset.ps === s.ps));
}

function liveInfo() {
  if (!app.data) return;
  const i = I();
  $('#boardName').textContent = i.name;
  $('#heroStatus').replaceChildren(...heroStatus().filter(Boolean));
  const src = i.u && i.u['Audio Source'];
  const m = src && /peak\s+(\d+)%/.exec(src.join(' '));
  if ($('#micBar')) { $('#micBar').style.width = (m ? +m[1] : 0) + '%'; $('#micVal').textContent = m ? m[1] + '%' : 'quiet'; }
  const rs = i.rs485, box = $('#rsStats');
  if (rs && box) {
    const age = rs.lastApplied >= 0 ? (rs.lastApplied < 60000 ? Math.round(rs.lastApplied / 1000) + ' s ago' : 'over a minute ago') : '-';
    box.replaceChildren(...[[rs.sending ? 'Transmitting' : rs.receiving ? 'Receiving' : 'Idle', 'State'], [rs.tx, 'TX frames'], [rs.applied, 'RX frames'],
      [rs.crc, 'CRC errors'], [age, 'Last RX'], [(rs.baud / 1000) + 'k', 'Baud rate']].map(([v, l]) => el('div', { class: 'stat' }, el('b', {}, v), el('span', {}, l))));
  }
  const sv = i.sinric, vs = $('#voiceStatus');
  if (sv && vs) {
    const st = sv.connected ? 'Connected to Sinric Pro' : sv.state.charAt(0).toUpperCase() + sv.state.slice(1);
    vs.replaceChildren(...[el('span', { class: 'badge ' + (sv.connected ? 'ok' : sv.error ? 'bad' : '') }, el('span', { class: 'dot' }), st),
      sv.fxDevice ? el('span', { class: 'badge' }, '· effects device set') : null,
      sv.error && !sv.connected ? el('span', { class: 'badge bad' }, '· ' + sv.error) : null].filter(Boolean));
    const lg = $('#voiceLog');
    if (lg) lg.replaceChildren(...((sv.log && sv.log.length) ? sv.log.map(l => el('li', {}, l)) : [el('li', {}, 'None yet')]));
  }
  const wn = $('#wifiNow');
  if (wn && i.wifi) wn.replaceChildren(...[['Signal', `${dbm(i.wifi.rssi)}, ${rssiWord(i.wifi.rssi)}`], ['Channel', i.wifi.channel], ['IP address', i.ip],
    ['Hostname', app.cfg && app.cfg.id ? `${app.cfg.id.mdns}.local` : '-']].flatMap(([k, v]) => [el('dt', {}, k), el('dd', {}, v)]));
  const kv = $('#boardKv');
  if (kv) {
    const up = i.uptime, upTxt = up > 86400 ? `${Math.floor(up / 86400)} d ${Math.floor(up % 86400 / 3600)} h` : up > 3600 ? `${Math.floor(up / 3600)} h ${Math.floor(up % 3600 / 60)} min` : `${Math.floor(up / 60)} min`;
    const rows = [['IP address', onWifi(i) ? i.ip : 'access point only'], ['MAC address', (i.mac || '').replace(/(..)(?!$)/g, '$1:').toUpperCase()],
      ['LED count', i.leds.count], ['Free heap', `${Math.round(i.freeheap / 1024)} KB`], ['Uptime', upTxt]];
    kv.replaceChildren(...rows.flatMap(([k, v]) => [el('dt', {}, k), el('dd', {}, v)]));
  }
  renderNotice();
}

/* ---------- start ---------- */
$('#tabs').addEventListener('click', ev => {
  const t = ev.target.closest('button[data-tab]');
  if (t && app.data) go(t.dataset.tab);
});
$('#boardSelect').addEventListener('change', ev => select(ev.target.value));
$('#addBtn').addEventListener('click', () => { $('#addForm').hidden = !$('#addForm').hidden; if (!$('#addForm').hidden) $('#addHost').focus(); });
$('#addCancel').addEventListener('click', () => { $('#addForm').hidden = true; });
$('#addForm').addEventListener('submit', async ev => {
  ev.preventDefault();
  const h = cleanHost($('#addHost').value);
  if (!h) return;
  saved.add(h); $('#addHost').value = ''; $('#addForm').hidden = true;
  const b = await probe(h);
  renderPicker();
  if (b.online) select(h); else toast(`${h} did not answer`);
});
{                                                  // deep links: /#sound, /#settings/wifi (old #link, #voice, #board still work)
  const [t, s] = location.hash.slice(1).split('/');
  if (['lights', 'presets', 'sound', 'settings'].includes(t)) app.tab = t;
  if (['link', 'voice', 'board', 'wifi', 'leds'].includes(t)) { app.tab = 'settings'; app.sub = t; }
  if (s && SUBS.some(([k]) => k === s)) app.sub = s;
}
discover();
