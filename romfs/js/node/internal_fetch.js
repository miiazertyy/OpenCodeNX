// fetch, Headers, Request, Response and FormData (the WHATWG Fetch
// Standard, as Node's undici shows them) on the console's HTTP client. The
// request is sent whole and the response arrives whole.
'use strict';

const { Blob, File, isBlob } = require('internal/blob');
const { inspect } = require('internal/util/inspect');
const { URLSearchParams } = require('internal/url');
const kInspect = Symbol.for('nodejs.util.inspect.custom');
const nx = internal.nx;

const kGuard = Symbol('guard');
const kList = Symbol('headers list');

function webidlError(context, msg) {
  return new TypeError(`${context}: ${msg}`);
}

const tokenRe = /^[!#$%&'*+\-.^_`|~0-9A-Za-z]+$/;
function normalizeValue(v) {
  return `${v}`.replace(/^[\t\n\r ]+|[\t\n\r ]+$/g, '');
}

// ── Headers ──

class Headers {
  constructor(init = undefined) {
    // name (lowercase) → { name (as first given), values: [] }
    this[kList] = new Map();
    this[kGuard] = 'none';
    if (init === undefined || init === null) {
      if (init === null) throw webidlError('Headers constructor', 'Value of "init" is not an object.');
      return;
    }
    fill(this, init, 'Headers constructor');
  }
  append(name, value) {
    checkArgs(arguments.length, 2, 'Headers.append');
    appendHeader(this, name, value, 'Headers.append');
  }
  delete(name) {
    checkArgs(arguments.length, 1, 'Headers.delete');
    name = `${name}`;
    if (!tokenRe.test(name)) throw webidlError('Headers.delete', `"${name}" is an invalid header name.`);
    if (this[kGuard] === 'immutable') throw new TypeError('immutable');
    this[kList].delete(name.toLowerCase());
  }
  get(name) {
    checkArgs(arguments.length, 1, 'Headers.get');
    name = `${name}`;
    if (!tokenRe.test(name)) throw webidlError('Headers.get', `"${name}" is an invalid header name.`);
    const e = this[kList].get(name.toLowerCase());
    return e ? e.values.join(', ') : null;
  }
  getSetCookie() {
    const e = this[kList].get('set-cookie');
    return e ? e.values.slice() : [];
  }
  has(name) {
    checkArgs(arguments.length, 1, 'Headers.has');
    name = `${name}`;
    if (!tokenRe.test(name)) throw webidlError('Headers.has', `"${name}" is an invalid header name.`);
    return this[kList].has(name.toLowerCase());
  }
  set(name, value) {
    checkArgs(arguments.length, 2, 'Headers.set');
    name = `${name}`;
    value = normalizeValue(value);
    if (!tokenRe.test(name)) throw webidlError('Headers.set', `"${name}" is an invalid header name.`);
    if (/[\0\r\n]/.test(value)) throw webidlError('Headers.set', `"${value}" is an invalid header value.`);
    if (this[kGuard] === 'immutable') throw new TypeError('immutable');
    this[kList].set(name.toLowerCase(), { name, values: [value] });
  }
  *entries() {
    const names = [...this[kList].keys()].sort();
    for (const n of names) {
      const e = this[kList].get(n);
      if (n === 'set-cookie') for (const v of e.values) yield [n, v];
      else yield [n, e.values.join(', ')];
    }
  }
  *keys() { for (const [k] of this.entries()) yield k; }
  *values() { for (const [, v] of this.entries()) yield v; }
  forEach(callback, thisArg = undefined) {
    if (typeof callback !== 'function') throw webidlError('Headers.forEach', 'Argument 1 is not a function.');
    for (const [k, v] of this.entries()) callback.call(thisArg, v, k, this);
  }
  [Symbol.iterator]() { return this.entries(); }
  [kInspect](depth, options) {
    const obj = {};
    for (const e of this[kList].values()) obj[e.name] = e.values.join(', ');
    options.depth ??= depth;
    return `Headers ${inspect(obj, options)}`;
  }
}
Object.defineProperty(Headers.prototype, Symbol.toStringTag, { value: 'Headers', configurable: true });

function checkArgs(n, need, ctx) {
  if (n < need) throw webidlError(ctx, `${need} argument${need > 1 ? 's' : ''} required, but${n ? ' only' : ''} ${n} present.`);
}

function appendHeader(h, name, value, ctx) {
  name = `${name}`;
  value = normalizeValue(value);
  if (!tokenRe.test(name)) throw webidlError(ctx, `"${name}" is an invalid header name.`);
  if (/[\0\r\n]/.test(value)) throw webidlError(ctx, `"${value}" is an invalid header value.`);
  if (h[kGuard] === 'immutable') throw new TypeError('immutable');
  const key = name.toLowerCase();
  const e = h[kList].get(key);
  if (e) e.values.push(value);
  else h[kList].set(key, { name, values: [value] });
}

function fill(h, init, ctx) {
  if (typeof init !== 'object' && typeof init !== 'function') {
    throw webidlError(ctx, "Argument 1 could not be converted to: record<ByteString, ByteString> or sequence<sequence<ByteString>>.");
  }
  if (typeof init[Symbol.iterator] === 'function') {
    for (const pair of init) {
      const p = [...pair];
      if (p.length !== 2) throw webidlError(ctx, 'expected name/value pair to be length 2, found ' + p.length + '.');
      appendHeader(h, p[0], p[1], 'Headers.append');
    }
  } else {
    for (const k of Reflect.ownKeys(init)) {
      if (typeof k === 'symbol') continue;
      const d = Reflect.getOwnPropertyDescriptor(init, k);
      if (d && d.enumerable) appendHeader(h, k, init[k], 'Headers.append');
    }
  }
}

// ── Bodies ──

const kBody = Symbol('body');      // { source: Uint8Array | null, stream, used }
function extractBody(body, keepalive) {
  if (body === null || body === undefined) return { bytes: null, type: null };
  if (typeof body === 'string') return { bytes: new TextEncoder().encode(body), type: 'text/plain;charset=UTF-8' };
  if (body instanceof URLSearchParams) {
    return { bytes: new TextEncoder().encode(body.toString()), type: 'application/x-www-form-urlencoded;charset=UTF-8' };
  }
  if (body instanceof ArrayBuffer) return { bytes: new Uint8Array(body.slice(0)), type: null };
  if (ArrayBuffer.isView(body)) return { bytes: new Uint8Array(body.buffer.slice(body.byteOffset, body.byteOffset + body.byteLength)), type: null };
  if (isBlob(body)) return { bytes: body[require('internal/blob').kHandle].slice(), type: body.type || null };
  if (body instanceof FormData) return serializeFormData(body);
  if (body && typeof body.getReader === 'function') return { stream: body, type: null };
  if (body && typeof body[Symbol.asyncIterator] === 'function') return { iterable: body, type: null };
  void keepalive;
  return { bytes: new TextEncoder().encode(`${body}`), type: 'text/plain;charset=UTF-8' };
}

function serializeFormData(fd) {
  const boundary = `----formdata-undici-0${`${Math.random()}`.slice(2, 13).padStart(11, '0')}`;
  const enc = new TextEncoder();
  const escape = (s) => s.replace(/\n/g, '%0A').replace(/\r/g, '%0D').replace(/"/g, '%22');
  const norm = (s) => s.replace(/\r(?!\n)|(?<!\r)\n/g, '\r\n');
  const parts = [];
  for (const [name, value] of fd) {
    if (typeof value === 'string') {
      parts.push(enc.encode(`--${boundary}\r\nContent-Disposition: form-data; name="${escape(norm(name))}"\r\n\r\n${norm(value)}\r\n`));
    } else {
      parts.push(enc.encode(`--${boundary}\r\nContent-Disposition: form-data; name="${escape(norm(name))}"` +
        `; filename="${escape(value.name)}"\r\nContent-Type: ${value.type || 'application/octet-stream'}\r\n\r\n`));
      parts.push(value[require('internal/blob').kHandle]);
      parts.push(enc.encode('\r\n'));
    }
  }
  parts.push(enc.encode(`--${boundary}--\r\n`));
  const size = parts.reduce((a, b) => a + b.length, 0);
  const bytes = new Uint8Array(size);
  let off = 0;
  for (const p of parts) {
    bytes.set(p, off);
    off += p.length;
  }
  return { bytes, type: `multipart/form-data; boundary=${boundary}` };
}

async function collect(extracted) {
  if (extracted.bytes !== undefined) return extracted.bytes;
  const chunks = [];
  if (extracted.stream) {
    const reader = extracted.stream.getReader();
    for (;;) {
      const { done, value } = await reader.read();
      if (done) break;
      chunks.push(typeof value === 'string' ? new TextEncoder().encode(value) : new Uint8Array(value.buffer, value.byteOffset, value.byteLength));
    }
  } else if (extracted.iterable) {
    for await (const value of extracted.iterable) {
      chunks.push(typeof value === 'string' ? new TextEncoder().encode(value) : new Uint8Array(value.buffer, value.byteOffset, value.byteLength));
    }
  }
  const size = chunks.reduce((a, b) => a + b.length, 0);
  const out = new Uint8Array(size);
  let off = 0;
  for (const c of chunks) {
    out.set(c, off);
    off += c.length;
  }
  return out;
}

function bodyStream(state) {
  if (state.stream === undefined) {
    if (state.extracted.stream) state.stream = state.extracted.stream;
    else {
      const { ReadableStream } = require('stream/web');
      let promise = null;
      state.stream = new ReadableStream({
        type: 'bytes',
        async pull(c) {
          promise ??= collect(state.extracted);
          const bytes = await promise;
          if (bytes && bytes.length) c.enqueue(bytes.slice());
          c.close();
          c.byobRequest?.respond(0);
        },
      });
    }
  }
  return state.stream;
}

const bodyMixin = {
  get body() {
    const s = this[kBody];
    if (s.extracted.bytes === null) return null;
    return bodyStream(s);
  },
  get bodyUsed() {
    const s = this[kBody];
    return s.used || Boolean(s.stream && s.stream.locked);
  },
  async arrayBuffer() { return (await consume(this, 'arrayBuffer')).buffer; },
  async bytes() { return consume(this, 'bytes'); },
  async text() { return new TextDecoder().decode(await consume(this, 'text')); },
  async json() { return JSON.parse(new TextDecoder().decode(await consume(this, 'json'))); },
  async blob() {
    const bytes = await consume(this, 'blob');
    return new Blob([bytes], { type: this.headers.get('content-type') || '' });
  },
  async formData() {
    const bytes = await consume(this, 'formData');
    const type = this.headers.get('content-type') || '';
    const fd = new FormData();
    if (/^application\/x-www-form-urlencoded/i.test(type)) {
      for (const [k, v] of new URLSearchParams(new TextDecoder().decode(bytes))) fd.append(k, v);
      return fd;
    }
    const m = /boundary=(?:"([^"]+)"|([^;]+))/i.exec(type);
    if (!/^multipart\/form-data/i.test(type) || !m) {
      throw new TypeError('Content-Type was not one of "multipart/form-data" or "application/x-www-form-urlencoded".');
    }
    const boundary = m[1] || m[2];
    const text = Buffer.from(bytes).toString('latin1');
    for (const part of text.split(`--${boundary}`).slice(1, -1)) {
      const sep = part.indexOf('\r\n\r\n');
      if (sep < 0) continue;
      const head = part.slice(2, sep);
      let body = part.slice(sep + 4);
      if (body.endsWith('\r\n')) body = body.slice(0, -2);
      const name = /name="([^"]*)"/i.exec(head)?.[1] ?? '';
      const filename = /filename="([^"]*)"/i.exec(head)?.[1];
      const ctype = /content-type:\s*([^\r\n]*)/i.exec(head)?.[1] ?? '';
      if (filename !== undefined) fd.append(name, new File([Buffer.from(body, 'latin1')], filename, { type: ctype }));
      else fd.append(name, Buffer.from(body, 'latin1').toString('utf8'));
    }
    return fd;
  },
};

// Bodies are read through their stream, as undici reads them.
async function consume(obj, what) {
  const s = obj[kBody];
  if (s.used || (s.stream && s.stream.locked)) throw new TypeError('Body is unusable: Body has already been read');
  void what;
  if (s.extracted.bytes === null) {
    s.used = true;
    return new Uint8Array(0);
  }
  const stream = bodyStream(s);
  s.used = true;
  return collect({ stream });
}

function installBody(C) {
  for (const k of Object.getOwnPropertyNames(bodyMixin)) {
    const d = Object.getOwnPropertyDescriptor(bodyMixin, k);
    d.enumerable = true;
    Object.defineProperty(C.prototype, k, d);
  }
}

// ── Request ──

const methods = new Set(['DELETE', 'GET', 'HEAD', 'OPTIONS', 'POST', 'PUT', 'PATCH']);
const kState = Symbol('state');
class Request {
  constructor(input, init = {}) {
    checkArgs(arguments.length, 1, 'Request constructor');
    if (init !== null && init !== undefined && typeof init !== 'object') throw webidlError('Request constructor', 'Expected init to be an object.');
    init ??= {};
    let base = null;
    let url;
    if (input instanceof Request) {
      base = input[kState];
      url = base.url;
    } else {
      try {
        url = new URL(`${input}`).href;
      } catch (e) {
        throw new TypeError(`Failed to parse URL from ${input}`, { cause: e });
      }
    }
    let method = init.method !== undefined ? `${init.method}` : base ? base.method : 'GET';
    if (!tokenRe.test(method)) throw new TypeError(`'${method}' is not a valid HTTP method.`);
    if (methods.has(method.toUpperCase())) method = method.toUpperCase();
    if (['CONNECT', 'TRACE', 'TRACK'].includes(method.toUpperCase())) throw new TypeError(`'${method}' HTTP method is unsupported.`);
    const headers = new Headers(init.headers !== undefined ? init.headers : base ? base.headers : undefined);
    const body = init.body !== undefined ? init.body : base ? base.body : null;
    if ((method === 'GET' || method === 'HEAD') && body !== null && body !== undefined) {
      throw new TypeError('Request with GET/HEAD method cannot have body.');
    }
    const extracted = extractBody(body);
    if (extracted.type && !headers.has('content-type')) headers.append('content-type', extracted.type);
    const AC = internal.load('internal_event_target');
    const controller = new AC.AbortController();
    const signal = init.signal !== undefined ? init.signal : base ? base.signal : null;
    if (signal) {
      if (signal.aborted) controller.abort(signal.reason);
      else signal.addEventListener('abort', () => controller.abort(signal.reason), { once: true });
    }
    this[kState] = {
      url, method, headers, body, signal: controller.signal,
      redirect: init.redirect ?? base?.redirect ?? 'follow',
      mode: init.mode ?? base?.mode ?? 'cors',
      credentials: init.credentials ?? base?.credentials ?? 'same-origin',
      cache: init.cache ?? base?.cache ?? 'default',
      integrity: init.integrity ?? base?.integrity ?? '',
      keepalive: Boolean(init.keepalive ?? base?.keepalive ?? false),
      referrer: init.referrer !== undefined ? (init.referrer === '' ? '' : 'about:client') : 'about:client',
      referrerPolicy: init.referrerPolicy ?? '',
      duplex: init.duplex ?? 'half',
    };
    this[kBody] = { extracted, used: false, stream: undefined };
  }
  get method() { return this[kState].method; }
  get url() { return this[kState].url; }
  get headers() { return this[kState].headers; }
  get destination() { return ''; }
  get referrer() { return this[kState].referrer; }
  get referrerPolicy() { return this[kState].referrerPolicy; }
  get mode() { return this[kState].mode; }
  get credentials() { return this[kState].credentials; }
  get cache() { return this[kState].cache; }
  get redirect() { return this[kState].redirect; }
  get integrity() { return this[kState].integrity; }
  get keepalive() { return this[kState].keepalive; }
  get isReloadNavigation() { return false; }
  get isHistoryNavigation() { return false; }
  get signal() { return this[kState].signal; }
  get duplex() { return this[kState].duplex; }
  clone() {
    if (this.bodyUsed) throw new TypeError('Request.clone: Body has already been consumed.');
    return new Request(this);
  }
  [kInspect](depth, options) {
    options.depth ??= depth;
    const obj = {
      method: this.method, url: this.url, headers: this.headers, destination: this.destination, referrer: this.referrer,
      referrerPolicy: this.referrerPolicy, mode: this.mode, credentials: this.credentials, cache: this.cache,
      redirect: this.redirect, integrity: this.integrity, keepalive: this.keepalive,
      isReloadNavigation: this.isReloadNavigation, isHistoryNavigation: this.isHistoryNavigation, signal: this.signal,
    };
    return `Request ${inspect(obj, options)}`;
  }
}
installBody(Request);
Object.defineProperty(Request.prototype, Symbol.toStringTag, { value: 'Request', configurable: true });

// ── Response ──

const statusTexts = {
  100: 'Continue', 101: 'Switching Protocols', 200: 'OK', 201: 'Created', 202: 'Accepted', 203: 'Non-Authoritative Information',
  204: 'No Content', 205: 'Reset Content', 206: 'Partial Content', 300: 'Multiple Choices', 301: 'Moved Permanently',
  302: 'Found', 303: 'See Other', 304: 'Not Modified', 307: 'Temporary Redirect', 308: 'Permanent Redirect',
  400: 'Bad Request', 401: 'Unauthorized', 402: 'Payment Required', 403: 'Forbidden', 404: 'Not Found',
  405: 'Method Not Allowed', 406: 'Not Acceptable', 408: 'Request Timeout', 409: 'Conflict', 410: 'Gone',
  411: 'Length Required', 412: 'Precondition Failed', 413: 'Payload Too Large', 414: 'URI Too Long',
  415: 'Unsupported Media Type', 416: 'Range Not Satisfiable', 418: "I'm a Teapot", 422: 'Unprocessable Entity',
  425: 'Too Early', 426: 'Upgrade Required', 428: 'Precondition Required', 429: 'Too Many Requests',
  431: 'Request Header Fields Too Large', 451: 'Unavailable For Legal Reasons', 500: 'Internal Server Error',
  501: 'Not Implemented', 502: 'Bad Gateway', 503: 'Service Unavailable', 504: 'Gateway Timeout',
  505: 'HTTP Version Not Supported',
};

class Response {
  constructor(body = null, init = {}) {
    if (init !== null && init !== undefined && typeof init !== 'object') throw webidlError('Response constructor', 'Expected init to be an object.');
    init ??= {};
    const status = init.status !== undefined ? Number(init.status) : 200;
    if (!(status >= 200 && status <= 599) || !Number.isInteger(status)) {
      throw new RangeError('init["status"] must be in the range of 200 to 599, inclusive.');
    }
    const statusText = init.statusText !== undefined ? `${init.statusText}` : '';
    const headers = new Headers(init.headers);
    const extracted = extractBody(body);
    if (body !== null && body !== undefined && [101, 204, 205, 304].includes(status)) {
      throw new TypeError('Response constructor: Invalid response status code ' + status);
    }
    if (extracted.type && !headers.has('content-type')) headers.append('content-type', extracted.type);
    this[kState] = { status, statusText, headers, type: 'default', url: '', redirected: false, urlList: [] };
    this[kBody] = { extracted, used: false, stream: undefined };
  }
  static error() {
    const r = new Response(null, { status: 200 });
    Object.assign(r[kState], { status: 0, type: 'error' });
    r[kState].headers[kGuard] = 'immutable';
    return r;
  }
  static json(data, init = {}) {
    const text = JSON.stringify(data);
    if (text === undefined) throw new TypeError('Value is not JSON serializable');
    const r = new Response(text, init);
    if (!r.headers.has('content-type') || r.headers.get('content-type') === 'text/plain;charset=UTF-8') {
      r.headers.set('content-type', 'application/json');
    }
    return r;
  }
  static redirect(url, status = 302) {
    let parsed;
    try {
      parsed = new URL(`${url}`);
    } catch (e) {
      throw new TypeError(`Failed to parse URL from ${url}`, { cause: e });
    }
    if (![301, 302, 303, 307, 308].includes(status)) throw new RangeError(`Invalid status code ${status}`);
    const r = new Response(null, { status });
    r.headers.set('location', parsed.href);
    r[kState].headers[kGuard] = 'immutable';
    return r;
  }
  get type() { return this[kState].type; }
  get url() { return this[kState].url; }
  get redirected() { return this[kState].redirected; }
  get status() { return this[kState].status; }
  get ok() { return this[kState].status >= 200 && this[kState].status <= 299; }
  get statusText() { return this[kState].statusText; }
  get headers() { return this[kState].headers; }
  clone() {
    if (this.bodyUsed) throw new TypeError('Response.clone: Body has already been consumed.');
    const r = new Response(null, { status: this.status === 0 ? 200 : this.status, statusText: this.statusText, headers: this.headers });
    Object.assign(r[kState], { ...this[kState], headers: r[kState].headers });
    r[kBody] = { extracted: this[kBody].extracted, used: false, stream: undefined };
    return r;
  }
  [kInspect](depth, options) {
    options.depth ??= depth;
    const obj = {
      status: this.status, statusText: this.statusText, headers: this.headers, body: this.body, bodyUsed: this.bodyUsed,
      ok: this.ok, redirected: this.redirected, type: this.type, url: this.url,
    };
    return `Response ${inspect(obj, options)}`;
  }
}
installBody(Response);
Object.defineProperty(Response.prototype, Symbol.toStringTag, { value: 'Response', configurable: true });

// ── FormData ──

const kEntries = Symbol('entries');
function formValue(value, filename) {
  if (typeof value !== 'object' || value === null || !isBlob(value)) return `${value}`;
  if (value instanceof File && filename === undefined) return value;
  return new File([value], filename !== undefined ? `${filename}` : value instanceof File ? value.name : 'blob', {
    type: value.type, lastModified: value instanceof File ? value.lastModified : undefined,
  });
}
class FormData {
  constructor(form = undefined) {
    if (form !== undefined) throw webidlError('FormData constructor', 'Argument 1 is not of type HTMLFormElement.');
    this[kEntries] = [];
  }
  append(name, value, filename = undefined) {
    checkArgs(arguments.length, 2, 'FormData.append');
    if (arguments.length === 3 && !isBlob(value)) {
      throw webidlError('FormData.append', "Failed to execute 'append' on 'FormData': parameter 2 is not of type 'Blob'");
    }
    this[kEntries].push([`${name}`, formValue(value, filename)]);
  }
  delete(name) {
    name = `${name}`;
    this[kEntries] = this[kEntries].filter(([n]) => n !== name);
  }
  get(name) {
    const e = this[kEntries].find(([n]) => n === `${name}`);
    return e ? e[1] : null;
  }
  getAll(name) { return this[kEntries].filter(([n]) => n === `${name}`).map(([, v]) => v); }
  has(name) { return this[kEntries].some(([n]) => n === `${name}`); }
  set(name, value, filename = undefined) {
    checkArgs(arguments.length, 2, 'FormData.set');
    name = `${name}`;
    const entry = [name, formValue(value, filename)];
    const i = this[kEntries].findIndex(([n]) => n === name);
    if (i < 0) this[kEntries].push(entry);
    else {
      this[kEntries][i] = entry;
      this[kEntries] = this[kEntries].filter(([n], j) => n !== name || j === i);
    }
  }
  *entries() { yield* this[kEntries].map((e) => e.slice()); }
  *keys() { for (const [k] of this[kEntries]) yield k; }
  *values() { for (const [, v] of this[kEntries]) yield v; }
  forEach(callback, thisArg = undefined) {
    for (const [k, v] of this[kEntries]) callback.call(thisArg, v, k, this);
  }
  [Symbol.iterator]() { return this.entries(); }
  [kInspect](depth, options) {
    const obj = {};
    for (const [k, v] of this[kEntries]) {
      if (k in obj) obj[k] = Array.isArray(obj[k]) ? [...obj[k], v] : [obj[k], v];
      else obj[k] = v;
    }
    options.depth ??= depth;
    return `FormData ${inspect(obj, options)}`;
  }
}
Object.defineProperty(FormData.prototype, Symbol.toStringTag, { value: 'FormData', configurable: true });

// ── fetch ──

const errorCodes = [
  [/refused/i, 'ECONNREFUSED'], [/resolve|getaddrinfo|not known|no address/i, 'ENOTFOUND'], [/timed? ?out/i, 'ETIMEDOUT'],
  [/reset/i, 'ECONNRESET'], [/certificate|ssl|tls/i, 'UNABLE_TO_VERIFY_LEAF_SIGNATURE'],
];

function fetch(input, init = undefined) {
  return new Promise((resolve, reject) => {
    let request;
    try {
      request = new Request(input, init);
    } catch (e) {
      reject(e);
      return;
    }
    const st = request[kState];
    if (st.signal.aborted) {
      reject(st.signal.reason);
      return;
    }
    const url = new URL(st.url);
    if (url.protocol === 'data:') {
      try {
        const { dataURLProcessor } = require('internal/data_url');
        const parsed = dataURLProcessor(url);
        if (parsed === 'failure') throw new TypeError('invalid data: URL');
        resolve(new Response(parsed.body, { headers: { 'content-type': parsed.mimeType.toString() } }));
      } catch (e) {
        reject(new TypeError('fetch failed', { cause: e }));
      }
      return;
    }
    if (url.protocol === 'blob:') {
      const blob = require('internal/blob').resolveObjectURL(st.url);
      if (blob) resolve(new Response(blob, { headers: { 'content-type': blob.type } }));
      else reject(new TypeError('fetch failed', { cause: new TypeError('invalid method') }));
      return;
    }
    if (url.protocol !== 'http:' && url.protocol !== 'https:') {
      reject(new TypeError('fetch failed', { cause: new Error('not implemented... yet...') }));
      return;
    }
    internal.ref();
    collect(request[kBody].extracted).then((bytes) => {
      internal.enqueue(() => {
        internal.unref();
        if (st.signal.aborted) {
          reject(st.signal.reason);
          return;
        }
        const headers = [...st.headers];
        if (!st.headers.has('accept')) headers.push(['accept', '*/*']);
        if (!st.headers.has('accept-language')) headers.push(['accept-language', '*']);
        if (!st.headers.has('sec-fetch-mode')) headers.push(['sec-fetch-mode', st.mode]);
        if (!st.headers.has('user-agent')) headers.push(['user-agent', 'node']);
        let res;
        try {
          res = nx.fetch(st.method, st.url, headers, bytes && bytes.length ? bytes : null, st.redirect === 'follow');
        } catch (e) {
          reject(new TypeError('fetch failed', { cause: e }));
          return;
        }
        if (res.error) {
          const cause = new Error(res.error);
          for (const [re, code] of errorCodes) {
            if (re.test(res.error)) {
              cause.code = code;
              break;
            }
          }
          reject(new TypeError('fetch failed', { cause }));
          return;
        }
        if (st.redirect === 'error' && res.status >= 300 && res.status < 400) {
          reject(new TypeError('fetch failed', { cause: new Error('unexpected redirect') }));
          return;
        }
        const body = [101, 204, 205, 304].includes(res.status) || st.method === 'HEAD' ? null : new Uint8Array(res.body);
        const response = new Response(null, { status: 200 });
        const h = new Headers();
        for (const [k, v] of res.headers) appendHeader(h, k, v, 'Headers.append');
        h[kGuard] = 'immutable';
        Object.assign(response[kState], {
          status: res.status, statusText: statusTexts[res.status] || '', headers: h, type: 'basic', url: st.url,
        });
        response[kBody] = { extracted: { bytes: body, type: null }, used: false, stream: undefined };
        resolve(response);
      });
    }, (e) => {
      internal.unref();
      reject(new TypeError('fetch failed', { cause: e }));
    });
  });
}

module.exports = { fetch, Headers, Request, Response, FormData };
