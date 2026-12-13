// url.js — URL and URLSearchParams for the console browser (QuickJS has
// neither). WHATWG URL's behaviour for the cases pages meet: special schemes
// with an authority, opaque ones (mailto:, data:, javascript:), relative
// references, dot segments and percent-encoding.
(function (NX) {
'use strict';

const SPECIAL = { 'http:': '80', 'https:': '443', 'ws:': '80', 'wss:': '443', 'ftp:': '21', 'file:': '' };

function enc(s, re) {
  return s.replace(re, c => encodeURIComponent(c));
}
const PATH_RE = /[\ud800-\udbff][\udc00-\udfff]|[\u0000- "<>`{}\u007f-￿]/g;
const QUERY_RE = /[\ud800-\udbff][\udc00-\udfff]|[\u0000- "<>\u007f-￿]/g;
const FRAG_RE = /[\ud800-\udbff][\udc00-\udfff]|[\u0000- "<>`\u007f-￿]/g;

function removeDots(path) {
  const out = [];
  const segs = path.split('/');
  for (let i = 0; i < segs.length; i++) {
    const s = segs[i], last = i === segs.length - 1;
    if (s === '.' || s.toLowerCase() === '%2e') { if (last) out.push(''); continue; }
    if (s === '..' || /^(\.|%2e)(\.|%2e)$/i.test(s)) {
      if (out.length > 1) out.pop();
      if (last) out.push('');
      continue;
    }
    out.push(s);
  }
  let r = out.join('/');
  if (!r.startsWith('/')) r = '/' + r;
  return r;
}

function splitRest(rest, p) {
  const h = rest.indexOf('#');
  if (h >= 0) { p.hash = rest.slice(h + 1); rest = rest.slice(0, h); } else p.hash = null;
  const q = rest.indexOf('?');
  if (q >= 0) { p.query = rest.slice(q + 1); rest = rest.slice(0, q); } else p.query = null;
  return rest;
}

// A URL's parts: protocol "https:", username, password, hostname, port ('' when
// the default), path, query (null or without '?'), hash (null or without '#'),
// opaque (no authority).
function parseAbsolute(s) {
  const m = /^([a-zA-Z][a-zA-Z0-9+.-]*):([\s\S]*)$/.exec(s);
  if (!m) return null;
  const protocol = m[1].toLowerCase() + ':';
  let rest = m[2];
  const p = { protocol, username: '', password: '', hostname: '', port: '', path: '', query: null, hash: null, opaque: false };
  if (!(protocol in SPECIAL)) {
    rest = splitRest(rest, p);
    if (rest.startsWith('//')) {
      rest = rest.slice(2);
      const slash = rest.indexOf('/');
      const auth = slash < 0 ? rest : rest.slice(0, slash);
      rest = slash < 0 ? '' : rest.slice(slash);
      if (!parseAuthority(auth, p, false)) return null;
      p.path = rest ? removeDots(rest) : '';
    } else if (rest.startsWith('/')) {
      p.path = removeDots(rest);
    } else {
      p.opaque = true;
      p.path = rest;
    }
    return p;
  }
  rest = rest.replace(/\\/g, '/');
  rest = splitRest(rest, p);
  if (protocol === 'file:') {
    if (rest.startsWith('//')) {
      rest = rest.slice(2);
      const slash = rest.indexOf('/');
      p.hostname = (slash < 0 ? rest : rest.slice(0, slash)).toLowerCase();
      rest = slash < 0 ? '/' : rest.slice(slash);
    }
    p.path = removeDots(rest);
    return p;
  }
  rest = rest.replace(/^\/*/, '');
  const end = rest.search(/[/]/);
  const auth = end < 0 ? rest : rest.slice(0, end);
  rest = end < 0 ? '/' : rest.slice(end);
  if (!parseAuthority(auth, p, true)) return null;
  p.path = removeDots(rest);
  return p;
}

function parseAuthority(auth, p, special) {
  const at = auth.lastIndexOf('@');
  if (at >= 0) {
    const cred = auth.slice(0, at);
    auth = auth.slice(at + 1);
    const c = cred.indexOf(':');
    p.username = enc(c < 0 ? cred : cred.slice(0, c), QUERY_RE);
    p.password = c < 0 ? '' : enc(cred.slice(c + 1), QUERY_RE);
  }
  let host = auth, port = '';
  const pm = /^(\[[^\]]*\]|[^:]*)(?::(\d*))?$/.exec(auth);
  if (!pm) return false;
  host = pm[1];
  port = pm[2] || '';
  if (port !== '') {
    if (+port > 65535) return false;
    port = String(+port);
    if (special && SPECIAL[p.protocol] === port) port = '';
  }
  if (special) {
    if (!host) return false;
    try { host = decodeURIComponent(host); } catch (e) { return false; }
    host = host.toLowerCase();
    if (/[\u0000\t\n\r #/:<>?@[\\\]^|]/.test(host.replace(/^\[.*\]$/, 'v6'))) return false;
  }
  p.hostname = host;
  p.port = port;
  return true;
}

function copy(p) { return Object.assign({}, p); }

function resolve(ref, b) {
  ref = ref.replace(/^[\u0000- ]+|[\u0000- ]+$/g, '').replace(/[\t\n\r]/g, '');
  const abs = parseAbsolute(ref);
  if (abs) {
    // "http:foo" relative to an http: base is a relative reference.
    if (abs.protocol === b.protocol && abs.protocol in SPECIAL && !/^[a-zA-Z][a-zA-Z0-9+.-]*:[/\\]/.test(ref))
      return resolve(ref.slice(ref.indexOf(':') + 1), b);
    return abs;
  }
  const special = b.protocol in SPECIAL;
  if (special) ref = ref.replace(/\\/g, '/');
  if (ref.startsWith('//')) return parseAbsolute(b.protocol + ref);
  if (b.opaque) {
    if (ref.startsWith('#')) { const p = copy(b); p.hash = ref.slice(1); return p; }
    return null;
  }
  const p = copy(b);
  if (ref === '') { p.hash = null; return p; }
  if (ref.startsWith('#')) { p.hash = ref.slice(1); return p; }
  const rest = splitRest(ref, p);
  if (rest === '') {
    if (p.query === null) p.query = b.query;
    return p;
  }
  if (rest.startsWith('/')) p.path = removeDots(rest);
  else {
    const dir = b.path.slice(0, b.path.lastIndexOf('/') + 1) || '/';
    p.path = removeDots(dir + rest);
  }
  return p;
}

function hostOf(p) { return p.hostname + (p.port ? ':' + p.port : ''); }

function hrefOf(p) {
  let s = p.protocol;
  if (!p.opaque && (p.protocol in SPECIAL || p.hostname || p.username)) {
    s += '//';
    if (p.username || p.password) s += p.username + (p.password ? ':' + p.password : '') + '@';
    s += hostOf(p);
  }
  s += p.opaque ? p.path : enc(p.path, PATH_RE);
  if (p.query !== null) s += '?' + enc(p.query, QUERY_RE);
  if (p.hash !== null) s += '#' + enc(p.hash, FRAG_RE);
  return s;
}

const kParts = Symbol('parts'), kParams = Symbol('params');

class URL {
  constructor(url, base) {
    url = String(url);
    let p;
    if (base !== undefined) {
      const b = base instanceof URL ? base[kParts] : new URL(String(base))[kParts];
      p = resolve(url, b);
    } else p = parseAbsolute(url.replace(/^[\u0000- ]+|[\u0000- ]+$/g, '').replace(/[\t\n\r]/g, ''));
    if (!p) throw new TypeError("Failed to construct 'URL': Invalid URL");
    this[kParts] = p;
    this[kParams] = null;
  }
  static canParse(url, base) { try { new URL(url, base); return true; } catch (e) { return false; } }
  static parse(url, base) { try { return new URL(url, base); } catch (e) { return null; } }
  get href() { return hrefOf(this[kParts]); }
  set href(v) { const u = new URL(v); this[kParts] = u[kParts]; this._sync(); }
  get origin() {
    const p = this[kParts];
    if (p.protocol === 'blob:') { try { return new URL(p.path).origin; } catch (e) { return 'null'; } }
    return p.protocol in SPECIAL && p.protocol !== 'file:' ? p.protocol + '//' + hostOf(p) : 'null';
  }
  get protocol() { return this[kParts].protocol; }
  set protocol(v) {
    v = String(v).replace(/:.*$/, '').toLowerCase() + ':';
    if (/^[a-z][a-z0-9+.-]*:$/.test(v) && (v in SPECIAL) === (this[kParts].protocol in SPECIAL)) {
      this[kParts].protocol = v;
      if (SPECIAL[v] === this[kParts].port) this[kParts].port = '';
    }
  }
  get username() { return this[kParts].username; }
  set username(v) { this[kParts].username = enc(String(v), QUERY_RE); }
  get password() { return this[kParts].password; }
  set password(v) { this[kParts].password = enc(String(v), QUERY_RE); }
  get host() { return hostOf(this[kParts]); }
  set host(v) { const p = copy(this[kParts]); if (parseAuthority(String(v), p, p.protocol in SPECIAL)) this[kParts] = Object.assign(p, { username: this[kParts].username, password: this[kParts].password }); }
  get hostname() { return this[kParts].hostname; }
  set hostname(v) { const p = this[kParts]; const q = copy(p); if (parseAuthority(String(v).replace(/:.*$/, ''), q, p.protocol in SPECIAL)) { p.hostname = q.hostname; } }
  get port() { return this[kParts].port; }
  set port(v) {
    v = String(v).replace(/\D.*$/, '');
    const p = this[kParts];
    if (v === '') { p.port = ''; return; }
    if (+v <= 65535) p.port = SPECIAL[p.protocol] === String(+v) ? '' : String(+v);
  }
  get pathname() { const p = this[kParts]; return p.opaque ? p.path : enc(p.path, PATH_RE); }
  set pathname(v) { const p = this[kParts]; if (!p.opaque) p.path = removeDots(String(v).startsWith('/') ? String(v) : '/' + v); }
  get search() { const q = this[kParts].query; return q === null || q === '' ? '' : '?' + enc(q, QUERY_RE); }
  set search(v) { v = String(v); this[kParts].query = v === '' ? null : v.replace(/^\?/, ''); this._sync(); }
  get hash() { const h = this[kParts].hash; return h === null || h === '' ? '' : '#' + enc(h, FRAG_RE); }
  set hash(v) { v = String(v); this[kParts].hash = v === '' ? null : v.replace(/^#/, ''); }
  get searchParams() {
    if (!this[kParams]) {
      this[kParams] = new URLSearchParams(this[kParts].query || '');
      this[kParams]._url = this;
    }
    return this[kParams];
  }
  _sync() { if (this[kParams]) this[kParams]._load(this[kParts].query || ''); }
  toString() { return this.href; }
  toJSON() { return this.href; }
}

// application/x-www-form-urlencoded, as browsers write it.
function formEncode(s) {
  return String(s).replace(/[\ud800-\udbff][\udc00-\udfff]|[^*\-._0-9A-Za-z ]/g, c => encodeURIComponent(c).replace(/[!'()~]/g, x => '%' + x.charCodeAt(0).toString(16).toUpperCase())).replace(/ /g, '+');
}
function formDecode(s) {
  s = s.replace(/\+/g, ' ');
  try { return decodeURIComponent(s); } catch (e) {
    return s.replace(/%([0-9a-fA-F]{2})/g, (m, h) => String.fromCharCode(parseInt(h, 16)));
  }
}

class URLSearchParams {
  constructor(init) {
    this._list = [];
    this._url = null;
    if (init === undefined || init === null) return;
    if (init instanceof URLSearchParams) { this._list = init._list.map(e => e.slice()); return; }
    if (typeof init === 'object') {
      if (typeof init[Symbol.iterator] === 'function') {
        for (const pair of init) {
          const a = Array.from(pair);
          if (a.length !== 2) throw new TypeError("Failed to construct 'URLSearchParams': Each pair must have exactly two items");
          this._list.push([String(a[0]), String(a[1])]);
        }
      } else for (const k of Object.keys(init)) this._list.push([k, String(init[k])]);
      return;
    }
    this._load(String(init));
  }
  _load(s) {
    this._list = [];
    if (s.startsWith('?')) s = s.slice(1);
    for (const part of s.split('&')) {
      if (!part) continue;
      const eq = part.indexOf('=');
      this._list.push(eq < 0 ? [formDecode(part), ''] : [formDecode(part.slice(0, eq)), formDecode(part.slice(eq + 1))]);
    }
  }
  _update() { if (this._url) { const s = this.toString(); this._url[kParts].query = s === '' ? null : s; } }
  get size() { return this._list.length; }
  append(k, v) { this._list.push([String(k), String(v)]); this._update(); }
  delete(k, v) { k = String(k); this._list = this._list.filter(e => !(e[0] === k && (v === undefined || e[1] === String(v)))); this._update(); }
  get(k) { k = String(k); const e = this._list.find(x => x[0] === k); return e ? e[1] : null; }
  getAll(k) { k = String(k); return this._list.filter(x => x[0] === k).map(x => x[1]); }
  has(k, v) { k = String(k); return this._list.some(x => x[0] === k && (v === undefined || x[1] === String(v))); }
  set(k, v) {
    k = String(k); v = String(v);
    const i = this._list.findIndex(x => x[0] === k);
    if (i < 0) this._list.push([k, v]);
    else { this._list[i][1] = v; this._list = this._list.filter((x, j) => j <= i || x[0] !== k); }
    this._update();
  }
  sort() { this._list.sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0)); this._update(); }
  forEach(fn, self) { for (const [k, v] of this._list) fn.call(self, v, k, this); }
  keys() { return this._list.map(e => e[0])[Symbol.iterator](); }
  values() { return this._list.map(e => e[1])[Symbol.iterator](); }
  entries() { return this._list.map(e => [e[0], e[1]])[Symbol.iterator](); }
  [Symbol.iterator]() { return this.entries(); }
  toString() { return this._list.map(e => formEncode(e[0]) + '=' + formEncode(e[1])).join('&'); }
}

NX.URL = URL;
NX.URLSearchParams = URLSearchParams;
NX.formEncode = formEncode;
NX.resolveURL = function (ref, base) {
  try { return new URL(ref, base).href; } catch (e) { return null; }
};
})(globalThis.__nxi);
