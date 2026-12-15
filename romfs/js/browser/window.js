// window.js — the console browser's window: timers on a virtual clock,
// location and history, storage, cookies, fetch and XMLHttpRequest, forms,
// focus and the default actions of clicks, observers, and script loading.
(function (NX, host) {
'use strict';
const G = globalThis;

NX.domGen = 1;
NX.url = 'about:blank';
NX.logs = [];
NX.dialogs = [];
NX.notes = [];
NX.pendingNav = null;
NX.loaded = false;

// ─── Clock and timers ───────────────────────────────────────────────────────

let vnow = 0, seq = 0, nextTimer = 1;
const timers = new Map();
NX.now = () => vnow;
function addTimer(fn, ms, args, repeat) {
  ms = Math.max(0, +ms || 0);
  const id = nextTimer++;
  timers.set(id, { due: vnow + ms, seq: seq++, fn, args, repeat: repeat ? Math.max(ms, 1) : 0 });
  return id;
}
function runTimer() {}
NX.tick = function (deadline) {
  let best = null, bestId = 0;
  for (const [id, t] of timers) if (!best || t.due < best.due || (t.due === best.due && t.seq < best.seq)) { best = t; bestId = id; }
  if (!best || best.due > deadline) return 0;
  if (best.due > vnow) vnow = best.due;
  if (best.repeat) { best.due = vnow + best.repeat; best.seq = seq++; } else timers.delete(bestId);
  try {
    if (typeof best.fn === 'function') best.fn.apply(G, best.args);
    else host.evalScript(String(best.fn), NX.url);
  } catch (e) { NX.reportError(e); }
  return 1;
};
NX.vnow = () => vnow;
NX.timerCount = () => timers.size;
NX.advance = ms => { vnow += ms; };

// ─── Console, errors and dialogs ────────────────────────────────────────────

const fmt = v => {
  if (typeof v === 'string') return v;
  if (v instanceof Error) return (v.name || 'Error') + ': ' + v.message;
  if (v && v.nodeType === 1) return '<' + v.localName + (v.id ? '#' + v.id : '') + '>';
  try { const s = JSON.stringify(v); return s === undefined ? String(v) : s; } catch (e) { return String(v); }
};
function log(level, args) {
  let text = args.map(fmt).join(' ');
  if (typeof args[0] === 'string' && /%[sdifoOc]/.test(args[0])) {
    let i = 1;
    text = args[0].replace(/%([sdifoOc%])/g, (m, c) => (c === '%' ? '%' : c === 'c' ? (i++, '') : i < args.length ? (c === 'd' || c === 'i' ? String(parseInt(args[i++], 10)) : c === 'f' ? String(+args[i++]) : fmt(args[i++])) : m));
    if (i < args.length) text += ' ' + args.slice(i).map(fmt).join(' ');
  }
  if (NX.logs.length < 500) NX.logs.push({ level, text: text.length > 2000 ? text.slice(0, 2000) + '…' : text });
}
const counts = new Map(), timesMap = new Map();
const consoleObj = {};
for (const lv of ['log', 'info', 'warn', 'error', 'debug', 'trace']) consoleObj[lv] = (...a) => log(lv === 'trace' ? 'debug' : lv, a);
Object.assign(consoleObj, {
  dir: (...a) => log('log', a), dirxml: (...a) => log('log', a), table: (...a) => log('log', a),
  assert: (c, ...a) => { if (!c) log('error', ['Assertion failed:', ...a]); },
  count: (l = 'default') => { counts.set(l, (counts.get(l) || 0) + 1); log('log', [l + ': ' + counts.get(l)]); },
  countReset: (l = 'default') => counts.delete(l),
  time: (l = 'default') => timesMap.set(l, vnow), timeEnd: (l = 'default') => { log('log', [l + ': ' + (vnow - (timesMap.get(l) || vnow)) + ' ms']); timesMap.delete(l); },
  timeLog: (l = 'default') => log('log', [l + ': ' + (vnow - (timesMap.get(l) || vnow)) + ' ms']),
  group: (...a) => { if (a.length) log('log', a); }, groupCollapsed: (...a) => { if (a.length) log('log', a); }, groupEnd: () => {}, clear: () => {},
});
NX.reportError = function (e) {
  const msg = e instanceof Error ? (e.name || 'Error') + ': ' + e.message : 'Uncaught ' + fmt(e);
  const where = e && e.stack ? '\n' + String(e.stack).split('\n').slice(0, 3).join('\n') : '';
  log('error', ['Uncaught ' + msg.replace(/^Uncaught /, '') + where]);
  if (NX.inErrorHandler) return;
  NX.inErrorHandler = true;
  try {
    const ev = new NX.ErrorEvent('error', { cancelable: true, message: msg, error: e, filename: NX.url });
    NX.dispatch(G, ev);
  } catch (x) {}
  NX.inErrorHandler = false;
};
NX.compileHandler = (code, el, type) =>
  new Function('event', 'with (this.ownerDocument || {}) { with (this.form || {}) { with (this) { return (function (event) {\n' + code + '\n}).call(this, event); } } }');

// ─── Location and history ───────────────────────────────────────────────────

NX.pageURL = () => NX.url;
let baseCache = null;   // [domGen, url, base]
NX.baseURL = function () {
  const doc = NX.doc;
  if (baseCache && baseCache[0] === NX.domGen && baseCache[1] === NX.url) return baseCache[2];
  let base = NX.url;
  if (doc) {
    const b = NX.descendants(doc).find(e => e.localName === 'base' && e.hasAttribute('href'));
    if (b) { const r = NX.resolveURL(b.getAttribute('href'), NX.url); if (r) base = r; }
  }
  baseCache = [NX.domGen, NX.url, base];
  return base;
};
function sameDocument(a, b) { return a.split('#')[0] === b.split('#')[0]; }
const sameDocEntries = [];   // {url, state} pushed by pushState or a fragment change
let historyIndex = 0;
let historyState = null;
function navigate(url, opts) {
  opts = opts || {};
  const target = NX.resolveURL(String(url), NX.baseURL());
  if (target === null) throw new NX.DOMException("Failed to set the 'href' property on 'Location': '" + url + "' is not a valid URL.", 'SyntaxError');
  if (/^javascript:/i.test(target)) {
    try { host.evalScript(decodeURIComponent(target.slice(11)), NX.url); } catch (e) { NX.reportError(e); }
    return;
  }
  if (!opts.reload && !opts.method && sameDocument(target, NX.url) && target.includes('#')) {
    const old = NX.url;
    NX.url = target;
    if (!sameDocEntries.length) sameDocEntries.push({ url: old, state: null });
    if (opts.replace) sameDocEntries[historyIndex] = { url: target, state: null };
    else { sameDocEntries.length = historyIndex + 1; sameDocEntries.push({ url: target, state: null }); historyIndex++; }
    historyState = null;
    if (old !== target) addTimer(() => NX.dispatch(G, new NX.HashChangeEvent('hashchange', { oldURL: old, newURL: target })), 0, []);
    return;
  }
  NX.pendingNav = Object.assign({ url: target, method: 'GET' }, opts);
}
NX.navigate = navigate;

const urlPart = k => () => { try { return new NX.URL(NX.url)[k]; } catch (e) { return ''; } };
class Location {
  get href() { return NX.url; }
  set href(v) { navigate(v); }
  get origin() { return urlPart('origin')(); }
  get protocol() { return urlPart('protocol')(); }
  get host() { return urlPart('host')(); }
  get hostname() { return urlPart('hostname')(); }
  get port() { return urlPart('port')(); }
  get pathname() { return urlPart('pathname')(); }
  get search() { return urlPart('search')(); }
  get hash() { return urlPart('hash')(); }
  set hash(v) { const u = new NX.URL(NX.url); u.hash = v; navigate(u.href); }
  set search(v) { const u = new NX.URL(NX.url); u.search = v; navigate(u.href); }
  set pathname(v) { const u = new NX.URL(NX.url); u.pathname = v; navigate(u.href); }
  set host(v) { const u = new NX.URL(NX.url); u.host = v; navigate(u.href); }
  set hostname(v) { const u = new NX.URL(NX.url); u.hostname = v; navigate(u.href); }
  set port(v) { const u = new NX.URL(NX.url); u.port = v; navigate(u.href); }
  set protocol(v) { const u = new NX.URL(NX.url); u.protocol = v; navigate(u.href); }
  get ancestorOrigins() { return []; }
  assign(v) { navigate(v); }
  replace(v) { navigate(v, { replace: true }); }
  reload() { NX.pendingNav = { url: NX.url, method: 'GET', reload: true }; }
  toString() { return NX.url; }
  valueOf() { return this; }
}
const location = new Location();

class History {
  get length() { return (NX.historyLength || 1) + Math.max(sameDocEntries.length, 1) - 1; }
  get state() { return historyState; }
  get scrollRestoration() { return 'auto'; }
  set scrollRestoration(v) {}
  _set(state, url, replace) {
    let target = NX.url;
    if (url !== undefined && url !== null) {
      target = NX.resolveURL(String(url), NX.baseURL());
      if (target === null || new NX.URL(target).origin !== new NX.URL(NX.url).origin)
        throw new NX.DOMException("Failed to execute 'pushState' on 'History': A history state object with URL '" + url + "' cannot be created in a document with origin '" + location.origin + "'.", 'SecurityError');
    }
    historyState = state === undefined ? null : JSON.parse(JSON.stringify(state === undefined ? null : state));
    if (!sameDocEntries.length) sameDocEntries.push({ url: NX.url, state: null });   // the page's own entry
    if (replace) sameDocEntries[historyIndex] = { url: target, state: historyState };
    else { sameDocEntries.length = historyIndex + 1; sameDocEntries.push({ url: target, state: historyState }); historyIndex++; }
    NX.url = target;
  }
  pushState(state, title, url) { this._set(state, url, false); }
  replaceState(state, title, url) { this._set(state, url, true); }
  go(n) {
    n = n | 0;
    if (n === 0) { location.reload(); return; }
    const to = historyIndex + n;
    if (to >= 0 && to < sameDocEntries.length) {
      addTimer(() => {
        const e = sameDocEntries[to];
        const old = NX.url;
        historyIndex = to;
        NX.url = e.url;
        historyState = e.state;
        NX.dispatch(G, new NX.PopStateEvent('popstate', { state: e.state }));
        if (old.split('#')[1] !== e.url.split('#')[1]) NX.dispatch(G, new NX.HashChangeEvent('hashchange', { oldURL: old, newURL: e.url }));
      }, 0, []);
      return;
    }
    NX.pendingNav = { history: to < 0 ? n + historyIndex : n - (Math.max(sameDocEntries.length, 1) - 1 - historyIndex) };
  }
  back() { this.go(-1); }
  forward() { this.go(1); }
}
const history = new History();

// ─── Storage ────────────────────────────────────────────────────────────────

function makeStorage(kind) {
  let data = null;
  const origin = () => { try { return new NX.URL(NX.url).origin; } catch (e) { return 'null'; } };
  const load = () => {
    if (data) return data;
    let raw = null;
    try { raw = host.storage(kind, origin()); } catch (e) {}
    data = new Map(Object.entries(raw ? JSON.parse(raw) : {}));
    return data;
  };
  const save = () => { try { host.setStorage(kind, origin(), JSON.stringify(Object.fromEntries(data))); } catch (e) {} };
  const api = {
    getItem(k) { const v = load().get(String(k)); return v === undefined ? null : v; },
    setItem(k, v) { load().set(String(k), String(v)); save(); },
    removeItem(k) { load().delete(String(k)); save(); },
    clear() { load().clear(); save(); },
    key(i) { return Array.from(load().keys())[i] ?? null; },
    get length() { return load().size; },
  };
  return new Proxy(api, {
    get(t, k) { if (typeof k !== 'string' || k in t) return t[k]; const v = load().get(k); return v === undefined ? undefined : v; },
    set(t, k, v) { t.setItem(k, v); return true; },
    deleteProperty(t, k) { t.removeItem(k); return true; },
    has(t, k) { return k in t || load().has(String(k)); },
    ownKeys() { return Array.from(load().keys()); },
    getOwnPropertyDescriptor(t, k) { const v = load().get(String(k)); return v === undefined ? undefined : { value: v, enumerable: true, configurable: true, writable: true }; },
  });
}

// ─── Cookies (document.cookie) ──────────────────────────────────────────────

// Lines of the Netscape cookie file: domain, subdomains, path, secure,
// expires, name, value; "#HttpOnly_" before the domain of HttpOnly ones.
function parseJar() {
  let lines = [];
  try { lines = host.jar(); } catch (e) {}
  return lines.map(l => {
    const f = l.split('\t');
    if (f.length < 7) return null;
    let domain = f[0], httpOnly = false;
    if (domain.startsWith('#HttpOnly_')) { httpOnly = true; domain = domain.slice(10); }
    return { domain: domain.replace(/^\./, '').toLowerCase(), sub: f[1] === 'TRUE' || f[0].startsWith('.'), path: f[2], secure: f[3] === 'TRUE', expires: +f[4], name: f[5], value: f.slice(6).join('\t'), httpOnly };
  }).filter(Boolean);
}
function writeJar(list) {
  host.setJar(list.map(c => (c.httpOnly ? '#HttpOnly_' : '') + (c.sub ? '.' : '') + c.domain + '\t' + (c.sub ? 'TRUE' : 'FALSE') + '\t' + c.path + '\t' + (c.secure ? 'TRUE' : 'FALSE') + '\t' + c.expires + '\t' + c.name + '\t' + c.value));
}
function cookieMatches(c, u) {
  const host = u.hostname;
  if (!(host === c.domain || (c.sub && host.endsWith('.' + c.domain)))) return false;
  const path = u.pathname || '/';
  if (!(path === c.path || path.startsWith(c.path.endsWith('/') ? c.path : c.path + '/') || c.path === '/')) return false;
  if (c.secure && u.protocol !== 'https:' && host !== 'localhost' && host !== '127.0.0.1') return false;
  if (c.expires && c.expires * 1000 < Date.now()) return false;
  return true;
}
NX.cookieString = function (url) {
  let u;
  try { u = new NX.URL(url); } catch (e) { return ''; }
  if (u.protocol !== 'http:' && u.protocol !== 'https:') return '';
  return parseJar().filter(c => !c.httpOnly && cookieMatches(c, u)).sort((a, b) => b.path.length - a.path.length).map(c => (c.name ? c.name + '=' : '') + c.value).join('; ');
};
NX.setCookie = function (url, text) {
  let u;
  try { u = new NX.URL(url); } catch (e) { return; }
  if (u.protocol !== 'http:' && u.protocol !== 'https:') return;
  const parts = text.split(';');
  const first = parts.shift();
  const eq = first.indexOf('=');
  const name = eq < 0 ? '' : first.slice(0, eq).trim(), value = eq < 0 ? first.trim() : first.slice(eq + 1).trim();
  const c = { domain: u.hostname, sub: false, path: u.pathname.replace(/\/[^/]*$/, '') || '/', secure: false, expires: 0, name, value, httpOnly: false };
  for (const p of parts) {
    const i = p.indexOf('=');
    const k = (i < 0 ? p : p.slice(0, i)).trim().toLowerCase(), v = i < 0 ? '' : p.slice(i + 1).trim();
    if (k === 'domain' && v) {
      const d = v.replace(/^\./, '').toLowerCase();
      if (u.hostname !== d && !u.hostname.endsWith('.' + d)) return;
      c.domain = d; c.sub = true;
    } else if (k === 'path') c.path = v.startsWith('/') ? v : '/';
    else if (k === 'secure') c.secure = true;
    else if (k === 'httponly') return;   // scripts cannot set those
    else if (k === 'max-age') { const n = parseInt(v, 10); if (!isNaN(n)) c.expires = n <= 0 ? 1 : Math.floor(Date.now() / 1000) + n; }
    else if (k === 'expires' && !parts.some(x => /^\s*max-age=/i.test(x))) { const t = Date.parse(v); if (!isNaN(t)) c.expires = Math.max(1, Math.floor(t / 1000)); }
  }
  const list = parseJar().filter(x => !(x.name === c.name && x.domain === c.domain && x.path === c.path));
  if (!(c.expires && c.expires * 1000 < Date.now())) list.push(c);
  writeJar(list);
};

// ─── Bytes, text and encodings ──────────────────────────────────────────────

function utf8Encode(s) {
  s = String(s);
  const out = [];
  for (let i = 0; i < s.length; i++) {
    let c = s.charCodeAt(i);
    if (c >= 0xd800 && c < 0xdc00 && i + 1 < s.length) { const d = s.charCodeAt(i + 1); if (d >= 0xdc00 && d < 0xe000) { c = 0x10000 + ((c - 0xd800) << 10) + (d - 0xdc00); i++; } else c = 0xfffd; }
    else if (c >= 0xd800 && c < 0xe000) c = 0xfffd;
    if (c < 0x80) out.push(c);
    else if (c < 0x800) out.push(0xc0 | (c >> 6), 0x80 | (c & 63));
    else if (c < 0x10000) out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
    else out.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 63), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
  }
  return new Uint8Array(out);
}
function utf8Decode(b) {
  let s = '';
  const chunk = [];
  const flush = () => { s += String.fromCharCode.apply(null, chunk); chunk.length = 0; };
  for (let i = 0; i < b.length;) {
    const c = b[i];
    let cp = 0xfffd, n = 1;
    if (c < 0x80) cp = c;
    else if (c >= 0xc2 && c < 0xe0 && i + 1 < b.length && (b[i + 1] & 0xc0) === 0x80) { cp = ((c & 31) << 6) | (b[i + 1] & 63); n = 2; }
    else if (c >= 0xe0 && c < 0xf0 && i + 2 < b.length && (b[i + 1] & 0xc0) === 0x80 && (b[i + 2] & 0xc0) === 0x80) { cp = ((c & 15) << 12) | ((b[i + 1] & 63) << 6) | (b[i + 2] & 63); n = 3; if (cp < 0x800 || (cp >= 0xd800 && cp < 0xe000)) cp = 0xfffd; }
    else if (c >= 0xf0 && c < 0xf5 && i + 3 < b.length && (b[i + 1] & 0xc0) === 0x80 && (b[i + 2] & 0xc0) === 0x80 && (b[i + 3] & 0xc0) === 0x80) { cp = ((c & 7) << 18) | ((b[i + 1] & 63) << 12) | ((b[i + 2] & 63) << 6) | (b[i + 3] & 63); n = 4; if (cp < 0x10000 || cp > 0x10ffff) cp = 0xfffd; }
    if (cp >= 0x10000) { cp -= 0x10000; chunk.push(0xd800 + (cp >> 10), 0xdc00 + (cp & 1023)); } else chunk.push(cp);
    if (chunk.length > 8000) flush();
    i += n;
  }
  flush();
  return s.charCodeAt(0) === 0xfeff ? s.slice(1) : s;
}
function toBytes(v) {
  if (v instanceof Uint8Array) return v;
  if (v instanceof ArrayBuffer) return new Uint8Array(v);
  if (ArrayBuffer.isView(v)) return new Uint8Array(v.buffer, v.byteOffset, v.byteLength);
  if (v instanceof Blob) return v._bytes;
  return utf8Encode(String(v));
}
class TextEncoder {
  get encoding() { return 'utf-8'; }
  encode(s) { return utf8Encode(s === undefined ? '' : s); }
  encodeInto(s, dest) { const b = utf8Encode(s); const n = Math.min(b.length, dest.length); dest.set(b.subarray(0, n)); return { read: s.length, written: n }; }
}
class TextDecoder {
  constructor(label) { this.encoding = String(label || 'utf-8').toLowerCase().replace(/^utf8$/, 'utf-8'); this.fatal = false; this.ignoreBOM = false; }
  decode(b) {
    if (b === undefined) return '';
    const bytes = toBytes(b);
    if (this.encoding === 'utf-8') return utf8Decode(bytes);
    let s = '';
    for (let i = 0; i < bytes.length; i++) s += String.fromCharCode(bytes[i]);
    return s;
  }
}
const B64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
function btoa(s) {
  s = String(s);
  if (/[^\u0000-ÿ]/.test(s)) throw new NX.DOMException("Failed to execute 'btoa' on 'Window': The string to be encoded contains characters outside of the Latin1 range.", 'InvalidCharacterError');
  let out = '';
  for (let i = 0; i < s.length; i += 3) {
    const a = s.charCodeAt(i), b = s.charCodeAt(i + 1), c = s.charCodeAt(i + 2);
    out += B64[a >> 2] + B64[((a & 3) << 4) | (b >> 4 || 0)] + (i + 1 < s.length ? B64[((b & 15) << 2) | (c >> 6 || 0)] : '=') + (i + 2 < s.length ? B64[c & 63] : '=');
  }
  return out;
}
function atob(s) {
  s = String(s).replace(/[\t\n\f\r ]/g, '');
  if (s.length % 4 === 0) s = s.replace(/==?$/, '');
  if (s.length % 4 === 1 || /[^A-Za-z0-9+/]/.test(s)) throw new NX.DOMException("Failed to execute 'atob' on 'Window': The string to be decoded is not correctly encoded.", 'InvalidCharacterError');
  let out = '', bits = 0, n = 0;
  for (const ch of s) { bits = (bits << 6) | B64.indexOf(ch); n += 6; if (n >= 8) { n -= 8; out += String.fromCharCode((bits >> n) & 255); } }
  return out;
}

class Blob {
  constructor(parts, opts) {
    const chunks = (parts || []).map(p => toBytes(p));
    const total = chunks.reduce((a, c) => a + c.length, 0);
    const b = new Uint8Array(total);
    let o = 0;
    for (const c of chunks) { b.set(c, o); o += c.length; }
    this._bytes = b;
    this.type = opts && opts.type ? String(opts.type).toLowerCase() : '';
  }
  get size() { return this._bytes.length; }
  text() { return Promise.resolve(utf8Decode(this._bytes)); }
  arrayBuffer() { return Promise.resolve(this._bytes.slice().buffer); }
  bytes() { return Promise.resolve(this._bytes.slice()); }
  slice(a, b, type) { const x = new Blob([], { type }); x._bytes = this._bytes.slice(a, b); return x; }
  stream() { const bytes = this._bytes; return { getReader() { let done = false; return { read() { if (done) return Promise.resolve({ done: true, value: undefined }); done = true; return Promise.resolve({ done: false, value: bytes }); }, releaseLock() {}, cancel() { return Promise.resolve(); } }; } }; }
}
class File extends Blob {
  constructor(parts, name, opts) { super(parts, opts); this.name = String(name); this.lastModified = (opts && opts.lastModified) || Date.now(); this.webkitRelativePath = ''; }
}
class FileReader extends NX.EventTarget {
  constructor() { super(); this.readyState = 0; this.result = null; this.error = null; }
  _read(blob, how) {
    this.readyState = 1;
    addTimer(() => {
      const b = blob._bytes;
      this.result = how === 'text' ? utf8Decode(b) : how === 'buffer' ? b.slice().buffer : how === 'binary' ? Array.from(b, c => String.fromCharCode(c)).join('') : 'data:' + (blob.type || 'application/octet-stream') + ';base64,' + btoa(Array.from(b, c => String.fromCharCode(c)).join(''));
      this.readyState = 2;
      for (const t of ['load', 'loadend']) { const ev = new NX.ProgressEvent(t, { loaded: b.length, total: b.length }); const h = this['on' + t]; this.dispatchEvent(ev); if (typeof h === 'function') h.call(this, ev); }
    }, 0, []);
  }
  readAsText(b) { this._read(b, 'text'); }
  readAsDataURL(b) { this._read(b, 'data'); }
  readAsArrayBuffer(b) { this._read(b, 'buffer'); }
  readAsBinaryString(b) { this._read(b, 'binary'); }
  abort() {}
}
const objectURLs = new Map();

// ─── fetch and XMLHttpRequest ───────────────────────────────────────────────

class Headers {
  constructor(init) {
    this._l = [];
    if (init instanceof Headers) this._l = init._l.map(x => x.slice());
    else if (Array.isArray(init)) for (const [k, v] of init) this.append(k, v);
    else if (init && typeof init === 'object') for (const k of Object.keys(init)) this.append(k, init[k]);
  }
  append(k, v) { this._l.push([String(k).toLowerCase(), String(v).trim()]); }
  set(k, v) { k = String(k).toLowerCase(); this._l = this._l.filter(x => x[0] !== k); this._l.push([k, String(v).trim()]); }
  get(k) { k = String(k).toLowerCase(); const v = this._l.filter(x => x[0] === k).map(x => x[1]); return v.length ? v.join(', ') : null; }
  getSetCookie() { return this._l.filter(x => x[0] === 'set-cookie').map(x => x[1]); }
  has(k) { k = String(k).toLowerCase(); return this._l.some(x => x[0] === k); }
  delete(k) { k = String(k).toLowerCase(); this._l = this._l.filter(x => x[0] !== k); }
  forEach(fn, self) { for (const [k, v] of this.entries()) fn.call(self, v, k, this); }
  entries() { const m = new Map(); for (const [k] of this._l) if (!m.has(k)) m.set(k, this.get(k)); return Array.from(m).sort((a, b) => (a[0] < b[0] ? -1 : 1))[Symbol.iterator](); }
  keys() { return Array.from(this.entries(), e => e[0])[Symbol.iterator](); }
  values() { return Array.from(this.entries(), e => e[1])[Symbol.iterator](); }
  [Symbol.iterator]() { return this.entries(); }
}

class FormData {
  constructor(form, submitter) {
    this._l = [];
    if (form) for (const [k, v] of formDataSet(form, submitter || null)) this._l.push([k, v]);
  }
  _v(v, name) { return v instanceof Blob ? (v instanceof File && name === undefined ? v : new File([v], name !== undefined ? String(name) : v instanceof File ? v.name : 'blob', { type: v.type })) : String(v); }
  append(k, v, name) { this._l.push([String(k), this._v(v, name)]); }
  set(k, v, name) { k = String(k); const i = this._l.findIndex(x => x[0] === k); const val = this._v(v, name); if (i < 0) this._l.push([k, val]); else { this._l[i][1] = val; this._l = this._l.filter((x, j) => j <= i || x[0] !== k); } }
  get(k) { k = String(k); const e = this._l.find(x => x[0] === k); return e ? e[1] : null; }
  getAll(k) { k = String(k); return this._l.filter(x => x[0] === k).map(x => x[1]); }
  has(k) { k = String(k); return this._l.some(x => x[0] === k); }
  delete(k) { k = String(k); this._l = this._l.filter(x => x[0] !== k); }
  forEach(fn, self) { for (const [k, v] of this._l) fn.call(self, v, k, this); }
  entries() { return this._l.map(e => e.slice())[Symbol.iterator](); }
  keys() { return this._l.map(e => e[0])[Symbol.iterator](); }
  values() { return this._l.map(e => e[1])[Symbol.iterator](); }
  [Symbol.iterator]() { return this.entries(); }
}

// A body as bytes or a string, with the Content-Type it implies.
function encodeBody(body) {
  if (body === undefined || body === null) return { data: null, type: null };
  if (typeof body === 'string') return { data: body, type: 'text/plain;charset=UTF-8' };
  if (body instanceof NX.URLSearchParams) return { data: body.toString(), type: 'application/x-www-form-urlencoded;charset=UTF-8' };
  if (body instanceof FormData) {
    const m = multipart(body._l);
    return { data: m.bytes, type: 'multipart/form-data; boundary=' + m.boundary };
  }
  if (body instanceof Blob) return { data: body._bytes.slice().buffer, type: body.type || null };
  if (body instanceof ArrayBuffer || ArrayBuffer.isView(body)) return { data: toBytes(body).slice().buffer, type: null };
  return { data: String(body), type: 'text/plain;charset=UTF-8' };
}
function multipart(list) {
  let boundary = '----WebKitFormBoundary';
  const abc = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789';
  for (let i = 0; i < 16; i++) boundary += abc[Math.floor(Math.random() * abc.length)];
  const parts = [];
  const esc = s => s.replace(/\n/g, '%0A').replace(/\r/g, '%0D').replace(/"/g, '%22');
  for (const [k, v] of list) {
    if (v instanceof File) {
      parts.push(utf8Encode('--' + boundary + '\r\nContent-Disposition: form-data; name="' + esc(k) + '"; filename="' + esc(v.name) + '"\r\nContent-Type: ' + (v.type || 'application/octet-stream') + '\r\n\r\n'));
      parts.push(v._bytes);
      parts.push(utf8Encode('\r\n'));
    } else parts.push(utf8Encode('--' + boundary + '\r\nContent-Disposition: form-data; name="' + esc(k) + '"\r\n\r\n' + String(v).replace(/\r?\n|\r/g, '\r\n') + '\r\n'));
  }
  parts.push(utf8Encode('--' + boundary + '--\r\n'));
  const b = new Blob(parts);
  return { bytes: b._bytes.buffer, boundary };
}
NX.multipart = multipart;

// One request through the console's HTTP client and the tab's cookies.
function request(method, url, headers, body, opts) {
  const h = {};
  if (headers) for (const [k, v] of headers) h[k] = v;
  let r;
  try { r = host.request(method, url, h, body === null ? undefined : body, opts || {}); } catch (e) { r = { error: String(e && e.message || e) }; }
  return r;
}
NX.request = request;

class Response {
  constructor(body, init) {
    init = init || {};
    this.status = init.status === undefined ? 200 : init.status;
    this.statusText = init.statusText || '';
    this.headers = init.headers instanceof Headers ? init.headers : new Headers(init.headers);
    this.type = 'basic';
    this.url = init.url || '';
    this.redirected = !!init.redirected;
    this.bodyUsed = false;
    if (body === undefined || body === null) this._bytes = new Uint8Array(0);
    else if (typeof body === 'string') this._text = body;
    else this._bytes = toBytes(encodeBody(body).data || '');
  }
  get ok() { return this.status >= 200 && this.status < 300; }
  get body() { const self = this; return { getReader() { let done = false; return { read() { if (done) return Promise.resolve({ done: true }); done = true; self.bodyUsed = true; return Promise.resolve({ done: false, value: self._raw() }); }, releaseLock() {}, cancel() { return Promise.resolve(); } }; }, locked: false }; }
  _raw() { if (!this._bytes) this._bytes = utf8Encode(this._text); return this._bytes; }
  _use() { if (this.bodyUsed) return Promise.reject(new TypeError("Failed to execute 'text' on 'Response': body stream already read")); this.bodyUsed = true; return null; }
  text() { return this._use() || Promise.resolve(this._text !== undefined ? this._text : utf8Decode(this._bytes)); }
  json() { return this._use() || new Promise((ok, no) => { try { ok(JSON.parse(this._text !== undefined ? this._text : utf8Decode(this._bytes))); } catch (e) { no(new SyntaxError(e.message)); } }); }
  arrayBuffer() { return this._use() || Promise.resolve(this._raw().slice().buffer); }
  bytes() { return this._use() || Promise.resolve(this._raw().slice()); }
  blob() { return this._use() || Promise.resolve(new Blob([this._raw()], { type: this.headers.get('content-type') || '' })); }
  formData() { return this.text().then(t => { const f = new FormData(); for (const [k, v] of new NX.URLSearchParams(t)) f.append(k, v); return f; }); }
  clone() { const r = new Response(null, { status: this.status, statusText: this.statusText, headers: new Headers(this.headers), url: this.url }); r._text = this._text; r._bytes = this._bytes; return r; }
  static json(data, init) { const r = new Response(JSON.stringify(data), init); if (!r.headers.has('content-type')) r.headers.set('content-type', 'application/json'); return r; }
  static error() { const r = new Response(null, { status: 0 }); r.type = 'error'; return r; }
  static redirect(url, status) { return new Response(null, { status: status || 302, headers: { location: url } }); }
}
class Request {
  constructor(input, init) {
    init = init || {};
    const src = input instanceof Request ? input : null;
    const url = src ? src.url : NX.resolveURL(String(input), NX.baseURL());
    if (url === null) throw new TypeError("Failed to construct 'Request': Invalid URL");
    this.url = url;
    this.method = String(init.method || (src ? src.method : 'GET')).toUpperCase();
    this.headers = new Headers(init.headers || (src ? src.headers : undefined));
    this._body = init.body !== undefined ? init.body : src ? src._body : null;
    this.credentials = init.credentials || (src ? src.credentials : 'same-origin');
    this.mode = init.mode || 'cors';
    this.cache = init.cache || 'default';
    this.redirect = init.redirect || 'follow';
    this.referrer = 'about:client';
    this.signal = init.signal || (src ? src.signal : new AbortController().signal);
    this.keepalive = !!init.keepalive;
  }
  clone() { return new Request(this); }
  text() { return Promise.resolve(typeof this._body === 'string' ? this._body : ''); }
  json() { return this.text().then(JSON.parse); }
}

// Beacons (analytics and telemetry) stay on the console; a note says so once.
let beaconsSkipped = 0;
function skipBeacon(url) {
  if (!beaconsSkipped++) NX.notes.push('The page sends telemetry beacons (the first to ' + String(url).split('?')[0] + '); the console browser does not send them.');
}
function fetch(input, init) {
  return new Promise((resolve, reject) => {
    let req;
    try { req = new Request(input, init); } catch (e) { reject(e); return; }
    if (req.signal && req.signal.aborted) { reject(req.signal.reason || new NX.DOMException('The user aborted a request.', 'AbortError')); return; }
    const url = req.url;
    if (/^data:/i.test(url)) {
      const m = /^data:([^,]*?)(;base64)?,([\s\S]*)$/i.exec(url);
      if (!m) { reject(new TypeError('Failed to fetch')); return; }
      const text = m[2] ? atob(decodeURIComponent(m[3])) : decodeURIComponent(m[3]);
      const bytes = new Uint8Array(text.length);
      for (let i = 0; i < text.length; i++) bytes[i] = text.charCodeAt(i) & 255;
      resolve(new Response(bytes, { status: 200, headers: { 'content-type': m[1] || 'text/plain;charset=US-ASCII' }, url }));
      return;
    }
    if (req.keepalive && req.method !== 'GET' && req.method !== 'HEAD') {
      // keepalive POSTs are telemetry sent as a page goes away, like beacons.
      skipBeacon(url);
      resolve(new Response(null, { status: 204, url }));
      return;
    }
    if (/^blob:/i.test(url)) {
      const b = objectURLs.get(url);
      if (!b) { reject(new TypeError('Failed to fetch')); return; }
      resolve(new Response(b._bytes, { status: 200, headers: { 'content-type': b.type }, url }));
      return;
    }
    if (!/^https?:/i.test(url)) { reject(new TypeError('Failed to fetch')); return; }
    const enc = encodeBody(req._body);
    if (enc.type && !req.headers.has('content-type')) req.headers.set('content-type', enc.type);
    const r = request(req.method, url, req.headers._l, enc.data, { credentials: req.credentials, redirect: req.redirect });
    if (r.error) { reject(new TypeError('Failed to fetch')); return; }
    const res = new Response(r.raw !== undefined ? new Uint8Array(r.raw) : r.body, { status: r.status, statusText: r.statusText, headers: r.headers, url: r.url || url, redirected: !!r.redirected });
    if (r.raw === undefined) { res._text = r.body; res._bytes = undefined; }
    resolve(res);
  });
}

class AbortSignal extends NX.EventTarget {
  constructor() { super(); this.aborted = false; this.reason = undefined; this.onabort = null; }
  throwIfAborted() { if (this.aborted) throw this.reason; }
  static abort(reason) { const c = new AbortController(); c.abort(reason); return c.signal; }
  static timeout(ms) { const c = new AbortController(); addTimer(() => c.abort(new NX.DOMException('signal timed out', 'TimeoutError')), ms, []); return c.signal; }
  static any(signals) { const c = new AbortController(); for (const s of signals) { if (s.aborted) { c.abort(s.reason); break; } s.addEventListener('abort', () => c.abort(s.reason)); } return c.signal; }
}
class AbortController {
  constructor() { this.signal = new AbortSignal(); }
  abort(reason) {
    const s = this.signal;
    if (s.aborted) return;
    s.aborted = true;
    s.reason = reason === undefined ? new NX.DOMException('signal is aborted without reason', 'AbortError') : reason;
    const ev = new NX.Event('abort');
    s.dispatchEvent(ev);
    if (typeof s.onabort === 'function') s.onabort(ev);
  }
}

class XMLHttpRequest extends NX.EventTarget {
  constructor() {
    super();
    this.readyState = 0; this.status = 0; this.statusText = ''; this.responseText = ''; this.responseURL = '';
    this.responseType = ''; this.timeout = 0; this.withCredentials = false; this._headers = []; this._resHeaders = []; this._response = null;
    this.upload = new NX.EventTarget();
  }
  open(method, url, async) {
    this._method = String(method).toUpperCase();
    this._url = NX.resolveURL(String(url), NX.baseURL());
    this._async = async !== false;
    this._headers = [];
    this._setState(1);
  }
  setRequestHeader(k, v) { this._headers.push([String(k), String(v)]); }
  getResponseHeader(k) { k = String(k).toLowerCase(); const v = this._resHeaders.filter(x => x[0].toLowerCase() === k).map(x => x[1]); return v.length ? v.join(', ') : null; }
  getAllResponseHeaders() { return this._resHeaders.map(x => x[0].toLowerCase() + ': ' + x[1] + '\r\n').join(''); }
  overrideMimeType() {}
  abort() { this._aborted = true; this.readyState = 0; }
  _fire(type, target) {
    target = target || this;
    const ev = new NX.ProgressEvent(type, { loaded: this.responseText.length, total: this.responseText.length });
    target.dispatchEvent(ev);
    const h = target['on' + type];
    if (typeof h === 'function') { try { h.call(target, ev); } catch (e) { NX.reportError(e); } }
  }
  _setState(n) { this.readyState = n; this._fire('readystatechange'); }
  get response() {
    if (this.responseType === '' || this.responseType === 'text') return this.responseText;
    if (this.responseType === 'json') { try { return JSON.parse(this.responseText); } catch (e) { return null; } }
    if (this.responseType === 'arraybuffer') return this._raw ? this._raw.slice().buffer : utf8Encode(this.responseText).buffer;
    if (this.responseType === 'blob') return new Blob([this._raw || this.responseText], { type: this.getResponseHeader('content-type') || '' });
    if (this.responseType === 'document') { const d = NX.newDocument(); NX.parseInto(d, this.responseText); return d; }
    return this.responseText;
  }
  get responseXML() { return this.responseType === 'document' ? this.response : null; }
  send(body) {
    const go = () => {
      if (this._aborted) return;
      const enc = encodeBody(this._method === 'GET' || this._method === 'HEAD' ? null : body);
      const hs = this._headers.slice();
      if (enc.type && !hs.some(h => h[0].toLowerCase() === 'content-type')) hs.push(['Content-Type', enc.type]);
      this._fire('loadstart');
      const r = request(this._method, this._url, hs, enc.data, { credentials: this.withCredentials ? 'include' : 'same-origin' });
      if (this._aborted) return;
      if (r.error) {
        this.status = 0;
        this._setState(4);
        this._fire('error');
        this._fire('loadend');
        return;
      }
      this.status = r.status; this.statusText = r.statusText || ''; this.responseURL = r.url || this._url;
      this._resHeaders = Array.isArray(r.headers) ? r.headers : Object.entries(r.headers || {});
      this.responseText = r.body || '';
      this._raw = r.raw !== undefined ? new Uint8Array(r.raw) : null;
      this._setState(2);
      this._setState(3);
      this._setState(4);
      this._fire('load');
      this._fire('loadend');
    };
    if (this._async) addTimer(go, 0, []); else go();
  }
}
XMLHttpRequest.UNSENT = 0; XMLHttpRequest.OPENED = 1; XMLHttpRequest.HEADERS_RECEIVED = 2; XMLHttpRequest.LOADING = 3; XMLHttpRequest.DONE = 4;

// ─── Forms ──────────────────────────────────────────────────────────────────

function formDataSet(form, submitter) {
  const out = [];
  for (const el of form.elements) {
    if (el._disabled() || el.closest('datalist')) continue;
    const t = el.localName === 'input' ? el.type : el.localName === 'button' ? el.type : '';
    const name = el.getAttribute('name');
    if (el.localName === 'button' || (el.localName === 'input' && /^(submit|image|reset|button)$/.test(t))) {
      if (el !== submitter) continue;
      if (t === 'image') { const p = name ? name + '.' : ''; out.push([p + 'x', '0'], [p + 'y', '0']); continue; }
    }
    if (el.localName === 'object' || el.localName === 'fieldset' || el.localName === 'output') continue;
    if ((t === 'checkbox' || t === 'radio') && !el.checked) continue;
    if (!name) continue;
    if (el.localName === 'select') { for (const o of el.options) if (o.selected && !o._disabled()) out.push([name, o.value]); continue; }
    if (t === 'file') {
      const files = el._files || [];
      if (!files.length) out.push([name, new File([], '', { type: 'application/octet-stream' })]);
      for (const f of files) out.push([name, f]);
      continue;
    }
    if (t === 'hidden' && name.toLowerCase() === '_charset_') { out.push([name, 'UTF-8']); continue; }
    out.push([name, el.value]);   // newlines become CRLF when the form is sent, not here
    const dn = el.getAttribute('dirname');
    if (dn && (el.localName === 'textarea' || /^(text|search)$/.test(t))) out.push([dn, 'ltr']);
  }
  return out;
}
NX.formDataSet = formDataSet;

NX.validity = function (el) {
  const v = { valueMissing: false, typeMismatch: false, patternMismatch: false, tooLong: false, tooShort: false, rangeUnderflow: false, rangeOverflow: false, stepMismatch: false, badInput: false, customError: !!el._custom, valid: true };
  if (!el.willValidate) return v;
  const t = el.localName === 'input' ? el.type : el.localName;
  const val = el.value;
  if (el.hasAttribute('required')) {
    if (t === 'checkbox') v.valueMissing = !el.checked;
    else if (t === 'radio') {
      const name = el.getAttribute('name');
      const group = name ? NX.descendants(el.form || el._doc()).filter(e => e.localName === 'input' && e.type === 'radio' && e.getAttribute('name') === name && e.form === el.form) : [el];
      v.valueMissing = !group.some(e => e.checked);
    } else if (t === 'file') v.valueMissing = !(el._files && el._files.length);
    else if (t === 'select') v.valueMissing = el.selectedOptions.every(o => o.value === '') || el.selectedIndex < 0;
    else v.valueMissing = val === '';
  }
  if (val !== '' && el.localName === 'input') {
    if (t === 'email') v.typeMismatch = !(el.multiple ? val.split(',') : [val]).every(x => /^[a-zA-Z0-9.!#$%&'*+/=?^_`{|}~-]+@[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?(?:\.[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?)*$/.test(x.trim()));
    if (t === 'url') v.typeMismatch = !/^[a-zA-Z][a-zA-Z0-9+.-]*:\S*$/.test(val);
    const pat = el.getAttribute('pattern');
    if (pat !== null && /^(text|search|url|tel|email|password)$/.test(t)) { try { v.patternMismatch = !new RegExp('^(?:' + pat + ')$', 'v').test(val); } catch (e) { try { v.patternMismatch = !new RegExp('^(?:' + pat + ')$', 'u').test(val); } catch (x) {} } }
    if (t === 'number' || t === 'range') {
      const n = +val, min = el.getAttribute('min'), max = el.getAttribute('max');
      if (min !== null && min !== '' && n < +min) v.rangeUnderflow = true;
      if (max !== null && max !== '' && n > +max) v.rangeOverflow = true;
      const step = el.getAttribute('step');
      if (step !== 'any' && t === 'number') { const s = +(step || 1), base = +(min || 0); if (s > 0 && Math.abs(((n - base) / s) - Math.round((n - base) / s)) > 1e-7) v.stepMismatch = true; }
    }
  }
  if ((el.localName === 'input' || el.localName === 'textarea') && el._value !== undefined && val !== '') {
    const minl = parseInt(el.getAttribute('minlength'), 10), maxl = parseInt(el.getAttribute('maxlength'), 10);
    if (!isNaN(minl) && val.length < minl) v.tooShort = true;
    if (!isNaN(maxl) && val.length > maxl) v.tooLong = true;
  }
  v.valid = !Object.keys(v).some(k => k !== 'valid' && v[k]);
  return v;
};
NX.validationMessage = function (el) {
  const v = NX.validity(el);
  if (v.valid) return '';
  if (v.customError) return el._custom;
  const t = el.localName === 'input' ? el.type : el.localName;
  if (v.valueMissing) return t === 'checkbox' ? 'Please check this box if you want to proceed.' : t === 'radio' ? 'Please select one of these options.' : t === 'select' ? 'Please select an item in the list.' : t === 'file' ? 'Please select a file.' : 'Please fill out this field.';
  if (v.typeMismatch) {
    if (t === 'email') { const val = el.value; return val.includes('@') ? "Please enter a part following '@'. '" + val + "' is incomplete." : "Please include an '@' in the email address. '" + val + "' is missing an '@'."; }
    return 'Please enter a URL.';
  }
  if (v.patternMismatch) return 'Please match the requested format.' + (el.title ? '\n' + el.title : '');
  if (v.tooShort) return 'Please lengthen this text to ' + el.getAttribute('minlength') + ' characters or more (you are currently using ' + el.value.length + ' characters).';
  if (v.tooLong) return 'Please shorten this text to no more than ' + el.getAttribute('maxlength') + ' characters (you are currently using ' + el.value.length + ' characters).';
  if (v.rangeUnderflow) return 'Value must be greater than or equal to ' + el.getAttribute('min') + '.';
  if (v.rangeOverflow) return 'Value must be less than or equal to ' + el.getAttribute('max') + '.';
  if (v.stepMismatch) return 'Please enter a valid value.';
  return 'Please enter a valid value.';
};

NX.submitForm = function (form, submitter, interactive) {
  if (form._submitting) return;
  if (interactive) {
    const novalidate = form.noValidate || (submitter && submitter.hasAttribute('formnovalidate'));
    if (!novalidate) {
      let first = null;
      for (const el of form.elements) {
        if (!el.willValidate || NX.validity(el).valid) continue;
        const ok = el.dispatchEvent(new NX.Event('invalid', { cancelable: true }));
        if (!first && ok) first = el;
      }
      if (first) {
        NX.focus(first);
        NX.notes.push('The form was not sent: ' + NX.describeEl(first) + ' says "' + NX.validationMessage(first) + '"');
        return;
      }
    }
    form._submitting = true;
    let ok;
    try { ok = form.dispatchEvent(new NX.SubmitEvent('submit', { bubbles: true, cancelable: true, submitter })); } finally { form._submitting = false; }
    if (!ok) return;
  }
  const attr = (a, f) => (submitter && submitter.hasAttribute(a) ? submitter.getAttribute(a) : form.getAttribute(f));
  let action = attr('formaction', 'action');
  action = NX.resolveURL(action === null || action === '' ? NX.url : action, NX.baseURL());
  let method = (attr('formmethod', 'method') || 'get').toLowerCase();
  if (method === 'dialog') { const d = form.closest('dialog'); if (d) d.close(submitter ? submitter.value : undefined); return; }
  if (method !== 'post') method = 'get';
  let enctype = (attr('formenctype', 'enctype') || '').toLowerCase();
  if (enctype !== 'multipart/form-data' && enctype !== 'text/plain') enctype = 'application/x-www-form-urlencoded';
  const target = attr('formtarget', 'target') || '';
  const data = formDataSet(form, submitter);
  const crlf = x => String(x).replace(/\r?\n|\r/g, '\r\n');
  const strings = data.map(([k, v]) => [crlf(k), v instanceof File ? v.name : crlf(v)]);
  if (/^javascript:/i.test(action)) { navigate(action); return; }
  if (/^mailto:/i.test(action)) { NX.notes.push('The form would open ' + action + ' (mail is not sent from here).'); return; }
  if (method === 'get') {
    const u = new NX.URL(action);
    u.search = new NX.URLSearchParams(strings).toString();
    u.hash = '';
    NX.pendingNav = { url: u.href.replace(/\?$/, '?'), method: 'GET', target, form: true };
    if (!strings.length) NX.pendingNav.url = u.href.replace(/\?$/, '') + '?';
    return;
  }
  let body, type;
  if (enctype === 'multipart/form-data') { const m = multipart(data); body = m.bytes; type = 'multipart/form-data; boundary=' + m.boundary; }
  else if (enctype === 'text/plain') { body = strings.map(([k, v]) => k + '=' + v + '\r\n').join(''); type = 'text/plain'; }
  else { body = new NX.URLSearchParams(strings).toString(); type = 'application/x-www-form-urlencoded'; }
  NX.pendingNav = { url: action, method: 'POST', body, contentType: type, target, form: true };
};

NX.uncheckGroup = function (radio) {
  const name = radio.getAttribute('name');
  if (!name) return;
  const form = radio.form;
  const scope = form || radio.getRootNode();
  for (const e of NX.descendants(scope.nodeType === 1 && form ? radio._doc() : scope)) {
    if (e !== radio && e.localName === 'input' && e.type === 'radio' && e.getAttribute('name') === name && e.form === form) { e._checked = false; e._dirtyChecked = true; }
  }
};
NX.labelsOf = function (el) {
  const out = [];
  const doc = el._doc();
  for (const l of NX.descendants(doc)) if (l.localName === 'label' && l.control === el) out.push(l);
  return NX.collection(out);
};

// ─── Focus and activation ───────────────────────────────────────────────────

NX.focusable = function (el) {
  if (!el || el.nodeType !== 1 || !el.isConnected || !NX.visible(el)) return false;
  if (el._disabled && el._disabled()) return false;
  if (el.hasAttribute('tabindex')) return true;
  if (el.isContentEditable) return true;
  const t = el.localName;
  if (t === 'a' || t === 'area') return el.hasAttribute('href');
  if (t === 'input') return el.type !== 'hidden';
  return /^(button|select|textarea|iframe|summary)$/.test(t);
};
NX.focus = function (el) {
  const doc = NX.doc;
  if (!doc) return;
  if (el && !NX.focusable(el)) return;
  const old = doc._active && doc._active.isConnected ? doc._active : null;
  if (old === el) return;
  if (old) {
    if (old._valueAtFocus !== undefined && old.value !== old._valueAtFocus && /^(input|textarea)$/.test(old.localName)) {
      old._valueAtFocus = undefined;
      NX.dispatch(old, new NX.Event('change', { bubbles: true }));
    }
    doc._active = null;
    NX.dispatch(old, new NX.FocusEvent('blur', { relatedTarget: el }));
    NX.dispatch(old, new NX.FocusEvent('focusout', { bubbles: true, relatedTarget: el }));
  }
  doc._active = el;
  if (el) {
    el._valueAtFocus = el.value;
    NX.dispatch(el, new NX.FocusEvent('focus', { relatedTarget: old }));
    NX.dispatch(el, new NX.FocusEvent('focusin', { bubbles: true, relatedTarget: old }));
  }
};

const INTERACTIVE = /^(a|button|details|embed|iframe|label|select|textarea|input)$/;
// The element whose activation behaviour a click on el runs.
function activationTarget(el) {
  for (let n = el; n && n.nodeType === 1; n = n.parentNode) {
    const t = n.localName;
    if ((t === 'a' || t === 'area') && n.hasAttribute('href')) return n;
    if (t === 'button' || (t === 'input' && n.type !== 'hidden')) return n;
    if (t === 'label') return n;
    if (t === 'summary' && n.parentNode && n.parentNode.localName === 'details' && n.parentNode.querySelector('summary') === n) return n;
  }
  return null;
}
NX.activate = function (target, ev) {
  const act = activationTarget(target);
  let restore = null;
  if (act && act.localName === 'input' && !act._disabled()) {
    if (act.type === 'checkbox') { const old = act.checked; restore = () => { act._checked = old; }; act.checked = !old; act._indeterminate = false; }
    else if (act.type === 'radio') {
      const name = act.getAttribute('name');
      const group = name ? NX.descendants(act._doc()).filter(e => e.localName === 'input' && e.type === 'radio' && e.getAttribute('name') === name && e.form === act.form) : [act];
      const prev = group.find(e => e.checked);
      const wasChecked = act.checked;
      restore = () => { act._checked = wasChecked; if (prev && prev !== act) prev._checked = true; };
      act.checked = true;
      if (wasChecked) restore = null, act._wasChecked = true;
    }
  }
  const notCanceled = NX.dispatch(target, ev);
  if (!act || (act._disabled && act._disabled())) return notCanceled;
  if (!notCanceled) { if (restore) restore(); return false; }
  const t = act.localName;
  if (t === 'input' && (act.type === 'checkbox' || (act.type === 'radio' && restore))) {
    if (act.isConnected) {
      NX.dispatch(act, new NX.InputEvent('input', { bubbles: true, composed: true }));
      NX.dispatch(act, new NX.Event('change', { bubbles: true }));
    }
  } else if (t === 'a' || t === 'area') {
    const href = act.getAttribute('href');
    const tgt = act.getAttribute('target') || '';
    if (act.hasAttribute('download')) NX.notes.push('The link downloads ' + act.href + ' (save it with the http tool or curl).');
    else navigate(href, { target: tgt === '_self' ? '' : tgt, link: true });
  } else if ((t === 'button' && act.type === 'submit') || (t === 'input' && (act.type === 'submit' || act.type === 'image'))) {
    const f = act.form;
    if (f) NX.submitForm(f, act, true);
  } else if ((t === 'button' || t === 'input') && act.type === 'reset') {
    const f = act.form;
    if (f) f.reset();
  } else if (t === 'label') {
    const c = act.control;
    if (c && c !== target && !c.contains(target) && !(target !== act && INTERACTIVE.test(target.localName) && act.contains(target))) {
      NX.focus(c);
      c.click();
    }
  } else if (t === 'summary') {
    const d = act.parentNode;
    d.toggleAttribute('open');
    addTimer(() => NX.dispatch(d, new NX.Event('toggle')), 0, []);
  } else if (t === 'button' && act.getAttribute('popovertarget')) {
    const p = act._doc().getElementById(act.getAttribute('popovertarget'));
    if (p) p.toggleAttribute('data-popover-open');
  }
  return true;
};

// ─── Observers and custom elements ──────────────────────────────────────────

NX.observers = [];
let mutationQueued = false;
NX.queueMutation = function (rec) {
  for (const o of NX.observers) {
    for (const [node, opt] of o._targets) {
      const direct = rec.target === node;
      if (!direct && !(opt.subtree && node.contains(rec.target))) continue;
      if (rec.type === 'childList' && !opt.childList) continue;
      if (rec.type === 'attributes' && !(opt.attributes || opt.attributeFilter || opt.attributeOldValue)) continue;
      if (rec.type === 'attributes' && opt.attributeFilter && !opt.attributeFilter.includes(rec.attributeName)) continue;
      if (rec.type === 'characterData' && !(opt.characterData || opt.characterDataOldValue)) continue;
      const r = { type: rec.type, target: rec.target, addedNodes: NX.collection(rec.addedNodes || []), removedNodes: NX.collection(rec.removedNodes || []), previousSibling: rec.previousSibling || null, nextSibling: rec.nextSibling || null, attributeName: rec.attributeName || null, attributeNamespace: null, oldValue: (rec.type === 'attributes' && opt.attributeOldValue) || (rec.type === 'characterData' && opt.characterDataOldValue) ? rec.oldValue : null };
      o._records.push(r);
      break;
    }
  }
  if (!mutationQueued && NX.observers.some(o => o._records.length)) {
    mutationQueued = true;
    Promise.resolve().then(() => {
      mutationQueued = false;
      for (const o of NX.observers.slice()) {
        if (!o._records.length) continue;
        const recs = o._records;
        o._records = [];
        try { o._cb.call(o, recs, o); } catch (e) { NX.reportError(e); }
      }
    });
  }
};
class MutationObserver {
  constructor(cb) { this._cb = cb; this._targets = new Map(); this._records = []; }
  observe(node, opt) {
    opt = Object.assign({}, opt);
    if (opt.attributeOldValue || opt.attributeFilter) opt.attributes = opt.attributes !== false;
    if (opt.characterDataOldValue) opt.characterData = opt.characterData !== false;
    this._targets.set(node, opt);
    if (!NX.observers.includes(this)) NX.observers.push(this);
  }
  disconnect() { this._targets.clear(); this._records = []; NX.observers = NX.observers.filter(o => o !== this); }
  takeRecords() { const r = this._records; this._records = []; return r; }
}
class IntersectionObserver {
  constructor(cb, opts) { this._cb = cb; this._els = new Set(); this.root = (opts && opts.root) || null; this.rootMargin = (opts && opts.rootMargin) || '0px'; this.thresholds = [0]; }
  observe(el) {
    if (this._els.has(el)) return;
    this._els.add(el);
    // Everything counts as on screen: lazy content loads at once.
    addTimer(() => {
      if (!this._els.has(el)) return;
      const r = NX.rect(el);
      const vis = NX.visible(el);
      try { this._cb([{ target: el, isIntersecting: vis, intersectionRatio: vis ? 1 : 0, boundingClientRect: r, intersectionRect: r, rootBounds: NX.rect(NX.doc.documentElement), time: vnow }], this); } catch (e) { NX.reportError(e); }
    }, 0, []);
  }
  unobserve(el) { this._els.delete(el); }
  disconnect() { this._els.clear(); }
  takeRecords() { return []; }
}
class ResizeObserver {
  constructor(cb) { this._cb = cb; this._els = new Set(); }
  observe(el) {
    this._els.add(el);
    addTimer(() => { if (!this._els.has(el)) return; const r = NX.rect(el); try { this._cb([{ target: el, contentRect: r, borderBoxSize: [{ inlineSize: r.width, blockSize: r.height }], contentBoxSize: [{ inlineSize: r.width, blockSize: r.height }] }], this); } catch (e) { NX.reportError(e); } }, 0, []);
  }
  unobserve(el) { this._els.delete(el); }
  disconnect() { this._els.clear(); }
}

const registry = new Map(), whenDefined = new Map();
NX.customElements = registry;
const customElements = {
  define(name, cls, opts) {
    name = String(name);
    if (registry.has(name)) throw new NX.DOMException("Failed to execute 'define' on 'CustomElementRegistry': the name \"" + name + "\" has already been used with this registry", 'NotSupportedError');
    registry.set(name, cls);
    cls._ceName = name;
    // Upgrade the elements already in the document.
    if (NX.doc) for (const el of NX.descendants(NX.doc)) if (el.localName === name && !(el instanceof cls)) upgrade(el, cls);
    const w = whenDefined.get(name);
    if (w) { w.resolve(cls); whenDefined.delete(name); }
  },
  get(name) { return registry.get(String(name)); },
  getName(cls) { return cls._ceName || null; },
  whenDefined(name) {
    name = String(name);
    if (registry.has(name)) return Promise.resolve(registry.get(name));
    if (!whenDefined.has(name)) { let resolve; const p = new Promise(r => { resolve = r; }); whenDefined.set(name, { p, resolve }); }
    return whenDefined.get(name).p;
  },
  upgrade(root) { for (const el of NX.descendants(root)) { const c = registry.get(el.localName); if (c && !(el instanceof c)) upgrade(el, c); } },
};
function upgrade(el, cls) {
  let fresh;
  NX.constructing = { tag: el.localName, doc: el.ownerDocument };
  try { fresh = new cls(); } catch (e) { NX.reportError(e); return; } finally { NX.constructing = null; }
  for (const a of el._attrs) fresh._attrs.push(new NX.Attr(a.name, a._value, fresh));
  while (el.firstChild) fresh.appendChild(el.firstChild);
  if (el.parentNode) el.parentNode.replaceChild(fresh, el);
  const obs = cls.observedAttributes || [];
  if (typeof fresh.attributeChangedCallback === 'function') for (const a of fresh._attrs) if (obs.includes(a.name)) { try { fresh.attributeChangedCallback(a.name, null, a._value); } catch (e) { NX.reportError(e); } }
}
// new MyElement(): HTMLElement's constructor without arguments.
const RealHTMLElement = NX.HTMLElement;
const origCtor = NX.Element;
function ceName(target) {
  if (NX.constructing) return NX.constructing.tag;
  for (const [n, c] of registry) if (c === target) return n;
  return null;
}
NX.ceName = ceName;

// ─── Scripts, styles and images as they enter the document ──────────────────

function scriptType(el) {
  const t = (el.getAttribute('type') || '').trim().toLowerCase();
  const lang = el.getAttribute('language');
  if (t === '' && (lang === null || lang === '' || /^javascript/i.test(lang))) return 'classic';
  if (/^(text|application)\/(x-)?(javascript|ecmascript)$|^text\/(jscript|livescript|javascript1\.[0-5])$/.test(t)) return 'classic';
  if (t === 'module') return 'module';
  return null;
}
NX.scriptType = scriptType;

NX.runScript = function (el, sourceOverride) {
  if (el._started) return;
  const kind = scriptType(el);
  if (!kind) return;
  if (kind === 'classic' && el.hasAttribute('nomodule')) return;
  el._started = true;
  let code, name;
  if (el.hasAttribute('src')) {
    const src = el.src;
    if (sourceOverride !== undefined) code = sourceOverride;
    else {
      const r = /^https?:/i.test(src) ? request('GET', src, [['Accept', '*/*']], null, { script: true }) : { error: 'unsupported' };
      if (r.error || r.status >= 400) {
        NX.logs.push({ level: 'error', text: 'Failed to load resource: ' + (r.error ? r.error : 'the server responded with a status of ' + r.status) + ' (' + src + ')' });
        addTimer(() => NX.dispatch(el, new NX.Event('error')), 0, []);
        return;
      }
      code = r.body;
    }
    name = src;
  } else { code = el.textContent; name = NX.url; }
  const prev = NX.currentScript;
  NX.currentScript = kind === 'classic' ? el : null;
  try {
    if (kind === 'module') host.evalModule(code, name);
    else host.evalScript(code, name);
  } catch (e) { NX.reportError(e); }
  NX.currentScript = prev;
  if (el.hasAttribute('src')) addTimer(() => NX.dispatch(el, new NX.Event('load')), 0, []);
};

function fetchCSS(link) {
  const href = link.href;
  if (!href || NX.linkedCSS.has(href) || !/^https?:/i.test(href)) return;
  if (NX.linkedCSS.size >= 24) return;
  const r = request('GET', href, [['Accept', 'text/css,*/*;q=0.1']], null, { css: true });
  NX.linkedCSS.set(href, r.error || r.status >= 400 ? '' : String(r.body || '').slice(0, 1 << 20));
  NX.styleGen++;
  addTimer(() => NX.dispatch(link, new NX.Event(r.error || r.status >= 400 ? 'error' : 'load')), 0, []);
}
NX.fetchCSS = fetchCSS;

NX.inserted = function (node) {
  NX.domGen++;
  if (node.nodeType !== 1) return;
  const els = [node, ...NX.descendants(node)];
  for (const el of els) {
    const t = el.localName;
    if (t === 'style' || t === 'link') NX.styleGen++;
    if (NX.parsingDocument || !NX.live) continue;
    if (t === 'script' && el.namespaceURI === NX.HTML_NS && !el._parserInserted) {
      if (el.hasAttribute('src')) { if (!el._queued) { el._queued = true; addTimer(() => { if (el.isConnected || true) NX.runScript(el); }, 0, []); } }
      else if (el.textContent !== '') NX.runScript(el);
    } else if (t === 'link' && /(^|\s)stylesheet(\s|$)/i.test(el.getAttribute('rel') || '')) fetchCSS(el);
    else if (t === 'img' && el.hasAttribute('src')) addTimer(() => NX.dispatch(el, new NX.Event('load')), 0, []);
    else if (t === 'iframe') addTimer(() => NX.dispatch(el, new NX.Event('load')), 0, []);
    if (typeof el.connectedCallback === 'function' && registry.has(t)) { try { el.connectedCallback(); } catch (e) { NX.reportError(e); } }
  }
};
NX.removed = function (node) {
  NX.domGen++;
  if (node.nodeType !== 1) return;
  for (const el of [node, ...NX.descendants(node)]) {
    if (el.localName === 'style' || el.localName === 'link') NX.styleGen++;
    if (typeof el.disconnectedCallback === 'function' && registry.has(el.localName)) { try { el.disconnectedCallback(); } catch (e) { NX.reportError(e); } }
  }
};
NX.attributeChanged = function (el, name, old, v) {
  NX.domGen++;
  if (!el.isConnected) return;
  if (el.localName === 'style' || (el.localName === 'link' && (name === 'href' || name === 'rel' || name === 'media'))) {
    NX.styleGen++;
    if (el.localName === 'link' && NX.live && name !== 'media') fetchCSS(el);
  }
  if (NX.live && el.localName === 'script' && name === 'src' && !el._started && !el._parserInserted && !el._queued) { el._queued = true; addTimer(() => NX.runScript(el), 0, []); }
  if (el.localName === 'img' && name === 'src' && NX.live) addTimer(() => NX.dispatch(el, new NX.Event('load')), 0, []);
  const cls = registry.get(el.localName);
  if (cls && typeof el.attributeChangedCallback === 'function' && (cls.observedAttributes || []).includes(name)) { try { el.attributeChangedCallback(name, old, v); } catch (e) { NX.reportError(e); } }
};

NX.documentWrite = function (doc, html) {
  if (NX.writing !== undefined && NX.writing !== null) { NX.writing += html; return; }
  const frag = NX.parseFragment(html, doc.body || doc.documentElement);
  const s = NX.currentScript;
  if (s && s.parentNode && !NX.loaded) s.parentNode.insertBefore(frag, s.nextSibling);
  else if (doc.body) doc.body.appendChild(frag);
};

// ─── Ranges, selection and tree walkers ─────────────────────────────────────

NX.createRange = function (doc) {
  const r = {
    startContainer: doc, startOffset: 0, endContainer: doc, endOffset: 0, collapsed: true, commonAncestorContainer: doc,
    setStart(n, o) { this.startContainer = n; this.startOffset = o; }, setEnd(n, o) { this.endContainer = n; this.endOffset = o; this.collapsed = false; },
    setStartBefore(n) { this.setStart(n.parentNode, n._idx); }, setStartAfter(n) { this.setStart(n.parentNode, n._idx + 1); },
    setEndBefore(n) { this.setEnd(n.parentNode, n._idx); }, setEndAfter(n) { this.setEnd(n.parentNode, n._idx + 1); },
    selectNode(n) { this.setStartBefore(n); this.setEndAfter(n); this._node = n; },
    selectNodeContents(n) { this.setStart(n, 0); this.setEnd(n, n.childNodes.length); this._node = n; this._contents = true; },
    collapse() { this.collapsed = true; },
    cloneRange() { return Object.assign(NX.createRange(doc), this); },
    toString() { return this._node ? this._node.textContent : ''; },
    getBoundingClientRect() { return this._node && this._node.nodeType === 1 ? NX.rect(this._node) : NX.rect(doc.body); },
    getClientRects() { return []; },
    createContextualFragment(html) { return NX.parseFragment(html, doc.body); },
    deleteContents() { if (this._node) { if (this._contents) this._node.replaceChildren(); else this._node.remove(); } },
    extractContents() { const f = doc.createDocumentFragment(); if (this._node) { if (this._contents) while (this._node.firstChild) f.appendChild(this._node.firstChild); else f.appendChild(this._node); } return f; },
    cloneContents() { const f = doc.createDocumentFragment(); if (this._node) { if (this._contents) for (const c of this._node.childNodes) f.appendChild(c.cloneNode(true)); else f.appendChild(this._node.cloneNode(true)); } return f; },
    insertNode(n) { const c = this.startContainer; if (c.nodeType === 1 || c.nodeType === 9 || c.nodeType === 11) c.insertBefore(n, c.childNodes[this.startOffset] || null); else if (c.parentNode) c.parentNode.insertBefore(n, c.nextSibling); },
    surroundContents(n) { if (this._node) { this._node.parentNode.insertBefore(n, this._node); n.appendChild(this._node); } },
    detach() {},
    compareBoundaryPoints() { return 0; },
    intersectsNode() { return true; },
  };
  return r;
};
let selectionRanges = [];
const selection = {
  get rangeCount() { return selectionRanges.length; },
  get isCollapsed() { return !selectionRanges.length || selectionRanges[0].collapsed; },
  get type() { return selectionRanges.length ? 'Range' : 'None'; },
  get anchorNode() { return selectionRanges[0] ? selectionRanges[0].startContainer : null; },
  get focusNode() { return selectionRanges[0] ? selectionRanges[0].endContainer : null; },
  get anchorOffset() { return 0; }, get focusOffset() { return 0; },
  getRangeAt(i) { return selectionRanges[i]; }, addRange(r) { selectionRanges = [r]; }, removeAllRanges() { selectionRanges = []; }, empty() { selectionRanges = []; },
  removeRange() { selectionRanges = []; }, collapse() {}, collapseToEnd() {}, collapseToStart() {}, extend() {}, setBaseAndExtent() {},
  selectAllChildren(n) { const r = NX.createRange(NX.doc); r.selectNodeContents(n); selectionRanges = [r]; },
  containsNode() { return false; }, deleteFromDocument() {}, modify() {},
  toString() { return selectionRanges.map(r => r.toString()).join(''); },
};

NX.treeWalker = function (root, what, filter, iterator) {
  what = what === undefined ? 0xffffffff : what >>> 0;
  const accept = n => {
    if (!(what & (1 << (n.nodeType - 1)))) return 3;
    if (!filter) return 1;
    const r = typeof filter === 'function' ? filter(n) : filter.acceptNode(n);
    return r;
  };
  const order = [];
  const walk = n => { order.push(n); for (const c of n.childNodes) walk(c); };
  walk(root);
  let pos = 0;
  const w = {
    root, whatToShow: what, filter: filter || null, currentNode: root, referenceNode: root, pointerBeforeReferenceNode: true,
    nextNode() {
      const list = []; const walk2 = n => { list.push(n); for (const c of n.childNodes) walk2(c); }; walk2(root);
      let i = list.indexOf(iterator ? this.referenceNode : this.currentNode);
      if (iterator && this.pointerBeforeReferenceNode) i--;
      for (let j = i + 1; j < list.length; j++) if (accept(list[j]) === 1) { if (iterator) { this.referenceNode = list[j]; this.pointerBeforeReferenceNode = false; } else this.currentNode = list[j]; return list[j]; }
      return null;
    },
    previousNode() {
      const list = []; const walk2 = n => { list.push(n); for (const c of n.childNodes) walk2(c); }; walk2(root);
      let i = list.indexOf(iterator ? this.referenceNode : this.currentNode);
      if (iterator && !this.pointerBeforeReferenceNode) { this.pointerBeforeReferenceNode = true; if (accept(list[i]) === 1) return list[i]; }
      for (let j = i - 1; j >= 0; j--) if (accept(list[j]) === 1 && (iterator || list[j] !== root || j === 0)) { if (j === 0 && !iterator && list[j] === root && accept(root) !== 1) return null; if (iterator) this.referenceNode = list[j]; else this.currentNode = list[j]; return list[j]; }
      return null;
    },
    firstChild() { for (const c of this.currentNode.childNodes) if (accept(c) === 1) { this.currentNode = c; return c; } return null; },
    lastChild() { const k = this.currentNode.childNodes; for (let i = k.length - 1; i >= 0; i--) if (accept(k[i]) === 1) { this.currentNode = k[i]; return k[i]; } return null; },
    parentNode() { for (let n = this.currentNode.parentNode; n && n !== root.parentNode; n = n.parentNode) if (accept(n) === 1) { this.currentNode = n; return n; } return null; },
    nextSibling() { for (let n = this.currentNode.nextSibling; n; n = n.nextSibling) if (accept(n) === 1) { this.currentNode = n; return n; } return null; },
    previousSibling() { for (let n = this.currentNode.previousSibling; n; n = n.previousSibling) if (accept(n) === 1) { this.currentNode = n; return n; } return null; },
    detach() {},
  };
  return w;
};

// ─── The window ─────────────────────────────────────────────────────────────

const screenObj = { width: 1280, height: 720, availWidth: 1280, availHeight: 720, colorDepth: 24, pixelDepth: 24, orientation: { type: 'landscape-primary', angle: 0, addEventListener() {} } };
const navigatorObj = {
  userAgent: NX.userAgent, appName: 'Netscape', appVersion: NX.userAgent.replace(/^Mozilla\//, ''), appCodeName: 'Mozilla', product: 'Gecko', productSub: '20030107',
  vendor: 'Google Inc.', vendorSub: '', platform: 'Linux aarch64', language: 'en-US', languages: ['en-US', 'en'], cookieEnabled: true, onLine: true,
  doNotTrack: null, hardwareConcurrency: 4, maxTouchPoints: 0, webdriver: false, pdfViewerEnabled: false, deviceMemory: 4,
  plugins: [], mimeTypes: [], javaEnabled: () => false,
  clipboard: { writeText: t => { NX.clipboard = String(t); return Promise.resolve(); }, readText: () => Promise.resolve(NX.clipboard || ''), write: () => Promise.resolve(), read: () => Promise.resolve([]) },
  sendBeacon: url => { skipBeacon(NX.resolveURL(String(url), NX.baseURL())); return true; },
  serviceWorker: { register: () => Promise.reject(new NX.DOMException('Service workers are not available here.', 'SecurityError')), getRegistrations: () => Promise.resolve([]), ready: new Promise(() => {}), controller: null, addEventListener() {} },
  permissions: { query: () => Promise.resolve({ state: 'prompt', addEventListener() {}, onchange: null }) },
  mediaDevices: { getUserMedia: () => Promise.reject(new NX.DOMException('Requested device not found', 'NotFoundError')), enumerateDevices: () => Promise.resolve([]), addEventListener() {} },
  geolocation: { getCurrentPosition: (ok, no) => { if (no) addTimer(() => no({ code: 1, message: 'User denied Geolocation' }), 0, []); }, watchPosition: () => 0, clearWatch() {} },
  userAgentData: { brands: [{ brand: 'Chromium', version: '120' }], mobile: false, platform: 'Linux', getHighEntropyValues: () => Promise.resolve({}) },
  storage: { estimate: () => Promise.resolve({ quota: 1e9, usage: 0 }), persist: () => Promise.resolve(false) },
  connection: { effectiveType: '4g', downlink: 10, rtt: 50, saveData: false, addEventListener() {} },
  locks: { request: (n, o, cb) => Promise.resolve((typeof o === 'function' ? o : cb)({ name: n })) },
  share: () => Promise.reject(new NX.DOMException('Share canceled', 'AbortError')), canShare: () => false, vibrate: () => false,
  getGamepads: () => [],
};
const performanceObj = {
  now: () => vnow, timeOrigin: Date.now(), timing: { navigationStart: Date.now() },
  mark: () => {}, measure: () => {}, clearMarks: () => {}, clearMeasures: () => {}, getEntries: () => [], getEntriesByType: () => [], getEntriesByName: () => [],
  toJSON: () => ({}), navigation: { type: 0 }, memory: { usedJSHeapSize: 0, totalJSHeapSize: 0, jsHeapSizeLimit: 0 }, addEventListener() {},
};
const cryptoObj = {
  getRandomValues(a) { for (let i = 0; i < a.length; i++) a[i] = Math.floor(Math.random() * 2 ** (8 * (a.BYTES_PER_ELEMENT || 1))); return a; },
  randomUUID() { const h = '0123456789abcdef'; let s = ''; for (let i = 0; i < 36; i++) s += i === 8 || i === 13 || i === 18 || i === 23 ? '-' : i === 14 ? '4' : i === 19 ? h[8 + Math.floor(Math.random() * 4)] : h[Math.floor(Math.random() * 16)]; return s; },
  subtle: {},
};

function structuredClone(v) {
  const seen = new Map();
  const clone = x => {
    if (x === null || typeof x !== 'object') { if (typeof x === 'function' || typeof x === 'symbol') throw new NX.DOMException("Failed to execute 'structuredClone' on 'Window': " + String(x) + ' could not be cloned.', 'DataCloneError'); return x; }
    if (seen.has(x)) return seen.get(x);
    let out;
    if (x instanceof Date) out = new Date(x.getTime());
    else if (x instanceof RegExp) out = new RegExp(x.source, x.flags);
    else if (x instanceof Map) { out = new Map(); seen.set(x, out); for (const [k, v] of x) out.set(clone(k), clone(v)); return out; }
    else if (x instanceof Set) { out = new Set(); seen.set(x, out); for (const v of x) out.add(clone(v)); return out; }
    else if (x instanceof ArrayBuffer) out = x.slice(0);
    else if (ArrayBuffer.isView(x)) out = new x.constructor(x);
    else if (x instanceof Blob) out = x;
    else if (Array.isArray(x)) { out = []; seen.set(x, out); x.forEach((v, i) => { out[i] = clone(v); }); return out; }
    else if (x.nodeType !== undefined) throw new NX.DOMException("Failed to execute 'structuredClone' on 'Window': " + x + ' could not be cloned.', 'DataCloneError');
    else { out = {}; seen.set(x, out); for (const k of Object.keys(x)) out[k] = clone(x[k]); return out; }
    seen.set(x, out);
    return out;
  };
  return clone(v);
}

// A MediaQueryList for matchMedia.
function matchMedia(q) {
  q = String(q);
  const m = { media: q, matches: NX.mediaMatches(q.replace(/^\s*\(?\s*/, s => s)), onchange: null, addListener() {}, removeListener() {}, addEventListener() {}, removeEventListener() {}, dispatchEvent() { return true; } };
  return m;
}

function defineGlobals() {
  const win = G;
  NX.win = win;
  const d = (k, v) => Object.defineProperty(win, k, { value: v, writable: true, configurable: true, enumerable: false });
  const g = (k, get, set) => Object.defineProperty(win, k, { get, set: set || (() => {}), configurable: true, enumerable: false });
  for (const k of ['window', 'self', 'top', 'parent', 'frames', 'globalThis']) g(k, () => win);
  g('document', () => NX.doc);
  g('location', () => location, v => navigate(v));
  g('history', () => history);
  g('opener', () => null);
  g('frameElement', () => null);
  g('closed', () => false);
  g('length', () => 0);
  g('origin', () => location.origin);
  g('isSecureContext', () => location.protocol === 'https:' || location.hostname === 'localhost' || location.hostname === '127.0.0.1');
  g('crossOriginIsolated', () => false);
  let name = '';
  g('name', () => name, v => { name = String(v); });
  let status = '';
  g('status', () => status, v => { status = String(v); });
  const local = makeStorage('local'), session = makeStorage('session');
  g('localStorage', () => local);
  g('sessionStorage', () => session);
  g('navigator', () => navigatorObj);
  g('clientInformation', () => navigatorObj);
  g('screen', () => screenObj);
  g('performance', () => performanceObj);
  g('crypto', () => cryptoObj);
  g('customElements', () => customElements);
  g('innerWidth', () => NX.viewport.width);
  g('innerHeight', () => NX.viewport.height);
  g('outerWidth', () => NX.viewport.width);
  g('outerHeight', () => NX.viewport.height + 80);
  g('devicePixelRatio', () => 1);
  g('screenX', () => 0); g('screenY', () => 0); g('screenLeft', () => 0); g('screenTop', () => 0);
  let sx = 0, sy = 0;
  g('scrollX', () => sx); g('scrollY', () => sy); g('pageXOffset', () => sx); g('pageYOffset', () => sy);
  NX.scrollBy = (x, y) => { sx = Math.max(0, sx + x); sy = Math.max(0, sy + y); };
  const scrollTo = (a, b) => { if (typeof a === 'object' && a) { sx = a.left !== undefined ? a.left : sx; sy = a.top !== undefined ? a.top : sy; } else { sx = +a || 0; sy = +b || 0; } };
  d('scrollTo', scrollTo); d('scroll', scrollTo);
  d('scrollBy', (a, b) => { if (typeof a === 'object' && a) NX.scrollBy(a.left || 0, a.top || 0); else NX.scrollBy(+a || 0, +b || 0); });
  d('console', consoleObj);
  d('setTimeout', (fn, ms, ...args) => addTimer(fn, ms, args, false));
  d('setInterval', (fn, ms, ...args) => addTimer(fn, ms, args, true));
  d('clearTimeout', id => { timers.delete(id); });
  d('clearInterval', id => { timers.delete(id); });
  d('setImmediate', (fn, ...args) => addTimer(fn, 0, args, false));
  d('clearImmediate', id => { timers.delete(id); });
  d('requestAnimationFrame', fn => addTimer(() => fn(vnow), 16, [], false));
  d('cancelAnimationFrame', id => { timers.delete(id); });
  d('requestIdleCallback', fn => addTimer(() => fn({ didTimeout: false, timeRemaining: () => 50 }), 1, [], false));
  d('cancelIdleCallback', id => { timers.delete(id); });
  d('queueMicrotask', fn => { Promise.resolve().then(fn).catch(e => NX.reportError(e)); });
  d('alert', msg => { NX.dialogs.push({ type: 'alert', message: String(msg === undefined ? '' : msg) }); });
  d('confirm', msg => { const ans = NX.confirmAnswer === undefined ? true : NX.confirmAnswer; NX.dialogs.push({ type: 'confirm', message: String(msg === undefined ? '' : msg), answer: ans }); return ans; });
  d('prompt', (msg, def) => { const ans = NX.promptAnswer !== undefined ? NX.promptAnswer : def === undefined ? '' : String(def); NX.dialogs.push({ type: 'prompt', message: String(msg === undefined ? '' : msg), answer: ans }); return ans; });
  d('print', () => { NX.notes.push('The page asked to print.'); });
  d('open', (url, target) => { const u = NX.resolveURL(url === undefined || url === '' ? 'about:blank' : String(url), NX.baseURL()); NX.pendingNav = { url: u, method: 'GET', target: target || '_blank' }; return null; });
  d('close', () => { NX.notes.push('The page asked to close its window.'); });
  d('stop', () => {});
  d('focus', () => {});
  d('blur', () => {});
  d('moveTo', () => {}); d('moveBy', () => {}); d('resizeTo', () => {}); d('resizeBy', () => {});
  d('postMessage', (data, origin) => { const c = structuredClone(data); addTimer(() => NX.dispatch(win, new NX.MessageEvent('message', { data: c, origin: location.origin, source: win })), 0, []); });
  d('getComputedStyle', (el, p) => NX.getComputedStyle(el, p));
  d('getSelection', () => selection);
  d('matchMedia', matchMedia);
  d('atob', atob);
  d('btoa', btoa);
  d('fetch', fetch);
  d('structuredClone', structuredClone);
  d('reportError', e => NX.reportError(e));
  d('find', () => false);
  d('captureEvents', () => {}); d('releaseEvents', () => {});
  d('addEventListener', NX.EventTarget.prototype.addEventListener);
  d('removeEventListener', NX.EventTarget.prototype.removeEventListener);
  d('dispatchEvent', ev => NX.dispatch(win, ev));
  for (const t of ['load', 'DOMContentLoaded', 'error', 'beforeunload', 'unload', 'hashchange', 'popstate', 'message', 'resize', 'scroll', 'focus', 'blur', 'online', 'offline', 'storage', 'pageshow', 'pagehide', 'unhandledrejection', 'rejectionhandled', 'keydown', 'keyup', 'click', 'visibilitychange']) {
    let h = null;
    if (t === 'DOMContentLoaded') continue;
    Object.defineProperty(win, 'on' + t, { get: () => h, set: v => { h = typeof v === 'function' ? v : null; (win._handlers || (win._handlers = Object.create(null)))[t] = h; }, configurable: true });
  }
  win._ls = null;
  const classes = {
    Event: NX.Event, CustomEvent: NX.CustomEvent, UIEvent: NX.UIEvent, MouseEvent: NX.MouseEvent, PointerEvent: NX.PointerEvent, WheelEvent: NX.WheelEvent,
    KeyboardEvent: NX.KeyboardEvent, InputEvent: NX.InputEvent, FocusEvent: NX.FocusEvent, SubmitEvent: NX.SubmitEvent, ErrorEvent: NX.ErrorEvent,
    ProgressEvent: NX.ProgressEvent, MessageEvent: NX.MessageEvent, PopStateEvent: NX.PopStateEvent, HashChangeEvent: NX.HashChangeEvent,
    PromiseRejectionEvent: NX.PromiseRejectionEvent, TouchEvent: NX.UIEvent, CompositionEvent: NX.UIEvent, ClipboardEvent: NX.Event, DragEvent: NX.MouseEvent,
    AnimationEvent: NX.Event, TransitionEvent: NX.Event, StorageEvent: NX.Event, BeforeUnloadEvent: NX.Event, PageTransitionEvent: NX.Event,
    EventTarget: NX.EventTarget, Node: NX.Node, NodeList: NX.NodeList, HTMLCollection: NX.HTMLCollection, CharacterData: NX.CharacterData,
    Text: NX.Text, Comment: NX.Comment, CDATASection: NX.Text, DocumentType: NX.DocumentType, DocumentFragment: NX.DocumentFragment, ShadowRoot: NX.DocumentFragment, Attr: NX.Attr,
    DOMTokenList: NX.DOMTokenList, Element: NX.Element, HTMLElement: NX.HTMLElement, SVGElement: NX.SVGElement, SVGSVGElement: NX.SVGElement, SVGGraphicsElement: NX.SVGElement, MathMLElement: NX.SVGElement, Document: NX.Document,
    HTMLDocument: NX.HTMLDocument, DOMException: NX.DOMException, URL: NX.URL, URLSearchParams: NX.URLSearchParams, Headers, Request, Response, FormData,
    Blob, File, FileReader, FileList: Array, AbortController, AbortSignal, XMLHttpRequest, XMLHttpRequestEventTarget: NX.EventTarget, TextEncoder, TextDecoder,
    MutationObserver, WebKitMutationObserver: MutationObserver, IntersectionObserver, ResizeObserver, Location, History, CSSStyleSheet: NX.CSSStyleSheet,
    Image: function Image(w, h) { const i = NX.doc.createElement('img'); if (w !== undefined) i.width = w; if (h !== undefined) i.height = h; return i; },
    Audio: function Audio(src) { const a = NX.doc.createElement('audio'); if (src) a.src = src; return a; },
    Option: function Option(text, value, defSel, sel) { const o = NX.doc.createElement('option'); if (text !== undefined) o.text = text; if (value !== undefined) o.value = value; if (defSel) o.defaultSelected = true; if (sel) o.selected = true; return o; },
    DOMParser: class DOMParser { parseFromString(s, type) { const doc = NX.newDocument(); if (/xml/.test(type) && !/html/.test(type)) doc.contentType = type; NX.parseInto(doc, String(s)); return doc; } },
    XMLSerializer: class XMLSerializer { serializeToString(n) { return NX.serialize(n); } },
    Range: function Range() { return NX.createRange(NX.doc); },
    NodeFilter: { FILTER_ACCEPT: 1, FILTER_REJECT: 2, FILTER_SKIP: 3, SHOW_ALL: 0xffffffff, SHOW_ELEMENT: 1, SHOW_ATTRIBUTE: 2, SHOW_TEXT: 4, SHOW_COMMENT: 128, SHOW_DOCUMENT: 256, SHOW_DOCUMENT_FRAGMENT: 1024 },
    CSS: { supports: () => true, escape: s => String(s).replace(/([\0-\x1f\x7f]|^-?\d)|^-$|[^\0-\x1f\x7f-￿\w-]/g, (m, c) => (c ? '\\' + c.charCodeAt(0).toString(16) + ' ' : '\\' + m)) },
    WebSocket: class WebSocket extends NX.EventTarget { constructor(url) { super(); this.url = String(url); this.readyState = 3; this.CONNECTING = 0; this.OPEN = 1; this.CLOSING = 2; this.CLOSED = 3; addTimer(() => { const e = new NX.Event('error'); this.dispatchEvent(e); if (this.onerror) this.onerror(e); const c = new NX.Event('close'); c.code = 1006; this.dispatchEvent(c); if (this.onclose) this.onclose(c); }, 0, []); NX.notes.push('The page opened a WebSocket to ' + url + ' (not connected in the console browser).'); } send() {} close() {} },
    EventSource: class EventSource extends NX.EventTarget { constructor(url) { super(); this.url = String(url); this.readyState = 2; } close() {} },
    BroadcastChannel: class BroadcastChannel extends NX.EventTarget { constructor(n) { super(); this.name = n; } postMessage() {} close() {} },
    MessageChannel: class MessageChannel { constructor() { const a = new NX.EventTarget(), b = new NX.EventTarget(); a.postMessage = d => addTimer(() => { const e = new NX.MessageEvent('message', { data: d }); b.dispatchEvent(e); if (b.onmessage) b.onmessage(e); }, 0, []); b.postMessage = d => addTimer(() => { const e = new NX.MessageEvent('message', { data: d }); a.dispatchEvent(e); if (a.onmessage) a.onmessage(e); }, 0, []); a.start = b.start = a.close = b.close = () => {}; this.port1 = a; this.port2 = b; } },
    Worker: class Worker extends NX.EventTarget { constructor(url) { super(); NX.notes.push('The page started a Worker (' + url + '), which the console browser does not run.'); } postMessage() {} terminate() {} },
    Notification: Object.assign(class Notification { constructor(t) { NX.notes.push('Notification: ' + t); } close() {} }, { permission: 'denied', requestPermission: () => Promise.resolve('denied') }),
    Intl: G.Intl,
  };
  for (const [k, v] of Object.entries(NX.classes)) classes[k] = v;
  for (const [k, v] of Object.entries(classes)) if (v !== undefined) d(k, v);
  // URL.createObjectURL lives on the URL class.
  NX.URL.createObjectURL = b => { const u = 'blob:' + location.origin + '/' + cryptoObj.randomUUID(); objectURLs.set(u, b); return u; };
  NX.URL.revokeObjectURL = u => { objectURLs.delete(u); };
  // Element ids as window properties.
  const proxyNames = new Set(Object.getOwnPropertyNames(win));
  NX.idGlobals = function () {
    for (const e of NX.descendants(NX.doc)) {
      const id = e.getAttribute('id');
      if (id && /^[A-Za-z_$][\w$]*$/.test(id) && !proxyNames.has(id) && !Object.prototype.hasOwnProperty.call(win, id)) {
        Object.defineProperty(win, id, { get: () => NX.doc.getElementById(id), set: v => { Object.defineProperty(win, id, { value: v, writable: true, configurable: true, enumerable: true }); }, configurable: true, enumerable: false });
      }
    }
  };
  // Unhandled rejections are reported like errors.
  NX.rejection = reason => { log('error', ['Uncaught (in promise) ' + fmt(reason)]); NX.dispatch(win, new NX.PromiseRejectionEvent('unhandledrejection', { reason })); };
}
NX.defineGlobals = defineGlobals;

// HTMLElement() without arguments: what custom element classes call.
const EP = NX.Element;
NX.wrapCustomCtor = function () {
  const handler = {
    construct(target, args, newTarget) {
      if (args.length === 0) {
        const name = ceName(newTarget);
        if (!name) throw new TypeError('Illegal constructor');
        const doc = (NX.constructing && NX.constructing.doc) || NX.doc;
        return Reflect.construct(target, [name, doc], newTarget);
      }
      return Reflect.construct(target, args, newTarget);
    },
  };
  return handler;
};
})(globalThis.__nxi, globalThis.__host);
