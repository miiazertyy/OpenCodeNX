// node:util
'use strict';

const nx = internal.nx;
const inspectModule = internal.load('internal_inspect');
const { inspect, format, formatWithOptions, stripVTControlCharacters } = inspectModule;
const types = require('util/types');

// ── TextEncoder / TextDecoder ──

class TextEncoder {
  get encoding() { return 'utf-8'; }
  encode(input = '') {
    const s = String(input);
    return new Uint8Array(nx.utf8Encode(s.isWellFormed() ? s : s.toWellFormed()));
  }
  encodeInto(src, dest) {
    const s = String(src);
    let read = 0, written = 0;
    for (const ch of s) {
      const bytes = this.encode(ch);
      if (written + bytes.length > dest.length) break;
      dest.set(bytes, written);
      written += bytes.length;
      read += ch.length;
    }
    return { read, written };
  }
  get [Symbol.toStringTag]() { return 'TextEncoder'; }
}

const encodingNames = {
  'unicode-1-1-utf-8': 'utf-8', 'utf8': 'utf-8', 'utf-8': 'utf-8', 'unicode11utf8': 'utf-8', 'unicode20utf8': 'utf-8', 'x-unicode20utf8': 'utf-8',
  'utf-16le': 'utf-16le', 'utf-16': 'utf-16le', 'ucs-2': 'utf-16le', 'unicode': 'utf-16le', 'csunicode': 'utf-16le', 'iso-10646-ucs-2': 'utf-16le', 'unicodefeff': 'utf-16le',
  'utf-16be': 'utf-16be', 'unicodefffe': 'utf-16be',
  'latin1': 'windows-1252', 'iso-8859-1': 'windows-1252', 'ascii': 'windows-1252', 'us-ascii': 'windows-1252', 'windows-1252': 'windows-1252',
  'cp1252': 'windows-1252', 'l1': 'windows-1252', 'iso8859-1': 'windows-1252', 'x-cp1252': 'windows-1252', 'iso_8859-1': 'windows-1252',
};

function toBytes(input) {
  if (input === undefined) return new Uint8Array(0);
  if (input instanceof ArrayBuffer || types.isSharedArrayBuffer(input)) return new Uint8Array(input);
  if (ArrayBuffer.isView(input)) return new Uint8Array(input.buffer, input.byteOffset, input.byteLength);
  throw internal.argTypeError('input', ['ArrayBuffer', 'ArrayBufferView'], input);
}

class TextDecoder {
  #encoding; #fatal; #ignoreBOM; #pending = null; #bomSeen = false;
  constructor(encoding = 'utf-8', options = {}) {
    const e = encodingNames[String(encoding).trim().toLowerCase()];
    if (!e) throw internal.codeError(RangeError, 'ERR_ENCODING_NOT_SUPPORTED', `The "${encoding}" encoding is not supported`);
    this.#encoding = e;
    this.#fatal = Boolean(options && options.fatal);
    this.#ignoreBOM = Boolean(options && options.ignoreBOM);
  }
  get encoding() { return this.#encoding; }
  get fatal() { return this.#fatal; }
  get ignoreBOM() { return this.#ignoreBOM; }
  decode(input, options = {}) {
    let bytes = toBytes(input);
    const stream = Boolean(options && options.stream);
    if (this.#pending) {
      const b = new Uint8Array(this.#pending.length + bytes.length);
      b.set(this.#pending);
      b.set(bytes, this.#pending.length);
      bytes = b;
      this.#pending = null;
    }
    let out;
    if (this.#encoding === 'utf-8') {
      let end = bytes.length;
      if (stream) {
        // Keep an incomplete sequence at the end for the next call.
        let k = end - 1, n = 0;
        while (k >= 0 && n < 3 && (bytes[k] & 0xC0) === 0x80) { k--; n++; }
        if (k >= 0) {
          const c = bytes[k];
          const need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
          if (need > end - k) end = k;
        }
        if (end < bytes.length) this.#pending = bytes.slice(end);
      }
      const part = bytes.subarray(0, end);
      if (this.#fatal) validateUtf8(part);
      out = nx.utf8Decode(part);
    } else if (this.#encoding === 'utf-16le' || this.#encoding === 'utf-16be') {
      let end = bytes.length & ~1;
      if (stream && end < bytes.length) this.#pending = bytes.slice(end);
      const le = this.#encoding === 'utf-16le';
      let s = '';
      for (let i = 0; i < end; i += 2) s += String.fromCharCode(le ? bytes[i] | (bytes[i + 1] << 8) : (bytes[i] << 8) | bytes[i + 1]);
      if (!stream && bytes.length & 1) {
        if (this.#fatal) throw internal.codeError(TypeError, 'ERR_ENCODING_INVALID_ENCODED_DATA', `The encoded data was not valid for encoding ${this.#encoding}`);
        s += '�';
      }
      out = s.toWellFormed();
    } else {
      const w1252 = [0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030, 0x160, 0x2039, 0x152, 0x8D, 0x17D, 0x8F,
        0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x9D, 0x17E, 0x178];
      let s = '';
      for (const b of bytes) s += String.fromCharCode(b >= 0x80 && b < 0xA0 ? w1252[b - 0x80] : b);
      out = s;
    }
    if (!this.#ignoreBOM && !this.#bomSeen && out.length) {
      if (out.charCodeAt(0) === 0xFEFF) out = out.slice(1);
      this.#bomSeen = true;
    }
    if (!stream) this.#bomSeen = false;
    return out;
  }
  get [Symbol.toStringTag]() { return 'TextDecoder'; }
}

function validateUtf8(b) {
  for (let i = 0; i < b.length;) {
    const c = b[i];
    let n = c < 0x80 ? 1 : c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
    let ok = n > 0 && i + n <= b.length;
    for (let k = 1; ok && k < n; k++) if ((b[i + k] & 0xC0) !== 0x80) ok = false;
    if (ok && n === 3) {
      const cp = ((c & 0x0F) << 12) | ((b[i + 1] & 0x3F) << 6) | (b[i + 2] & 0x3F);
      if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) ok = false;
    }
    if (ok && n === 4) {
      const cp = ((c & 0x07) << 18) | ((b[i + 1] & 0x3F) << 12) | ((b[i + 2] & 0x3F) << 6) | (b[i + 3] & 0x3F);
      if (cp < 0x10000 || cp > 0x10FFFF) ok = false;
    }
    if (!ok) throw internal.codeError(TypeError, 'ERR_ENCODING_INVALID_ENCODED_DATA', 'The encoded data was not valid for encoding utf-8');
    i += n;
  }
}

// ── promisify / callbackify ──

const kCustomPromisify = Symbol.for('nodejs.util.promisify.custom');
const kCustomPromisifyArgs = Symbol.for('nx.promisify.customArgs');

function promisify(original) {
  internal.validateFunction(original, 'original');
  if (original[kCustomPromisify]) {
    const fn = original[kCustomPromisify];
    internal.validateFunction(fn, 'util.promisify.custom');
    return Object.defineProperty(fn, kCustomPromisify, { value: fn, enumerable: false, writable: false, configurable: true });
  }
  const argNames = original[kCustomPromisifyArgs];
  function fn(...args) {
    return new Promise((resolve, reject) => {
      args.push((err, ...values) => {
        if (err) return reject(err);
        if (argNames !== undefined && values.length > 1) {
          const obj = {};
          for (let i = 0; i < argNames.length; i++) obj[argNames[i]] = values[i];
          resolve(obj);
        } else {
          resolve(values[0]);
        }
      });
      Reflect.apply(original, this, args);
    });
  }
  Object.setPrototypeOf(fn, Object.getPrototypeOf(original));
  Object.defineProperty(fn, kCustomPromisify, { value: fn, enumerable: false, writable: false, configurable: true });
  const descs = Object.getOwnPropertyDescriptors(original);
  for (const k of Reflect.ownKeys(descs)) {
    if (k === 'length' || k === 'name' || k === 'prototype') continue;
    try { Object.defineProperty(fn, k, descs[k]); } catch {}
  }
  return fn;
}
promisify.custom = kCustomPromisify;

function callbackify(original) {
  internal.validateFunction(original, 'original');
  function callbackified(...args) {
    const cb = args.pop();
    internal.validateFunction(cb, 'last argument');
    const onOk = (ret) => internal.process.nextTick(cb, null, ret);
    const onErr = (rej) => {
      if (!rej) {
        const e = internal.codeError(Error, 'ERR_FALSY_VALUE_REJECTION', 'Promise was rejected with falsy value');
        e.reason = rej;
        rej = e;
      }
      internal.process.nextTick(cb, rej);
    };
    Reflect.apply(original, this, args).then(onOk, onErr);
  }
  Object.setPrototypeOf(callbackified, Object.getPrototypeOf(original));
  Object.defineProperties(callbackified, {
    length: { value: original.length + 1, configurable: true },
    name: { value: `${original.name}Callbackified`, configurable: true },
  });
  return callbackified;
}

// ── inherits / deprecate / debuglog ──

function inherits(ctor, superCtor) {
  if (ctor === undefined || ctor === null) throw internal.argTypeError('ctor', 'Function', ctor);
  if (superCtor === undefined || superCtor === null) throw internal.argTypeError('superCtor', 'Function', superCtor);
  if (superCtor.prototype === undefined) throw internal.argTypeError('superCtor.prototype', 'object', superCtor.prototype);
  Object.defineProperty(ctor, 'super_', { value: superCtor, writable: true, configurable: true });
  Object.setPrototypeOf(ctor.prototype, superCtor.prototype);
}

const deprecationsWarned = internal.deprecationsWarned ??= new Set();   // shared with internal/util
function deprecate(fn, msg, code) {
  internal.validateFunction(fn, 'fn');
  if (internal.process.noDeprecation) return fn;
  let warned = false;
  function deprecated(...args) {
    if (!warned && !(code !== undefined && deprecationsWarned.has(code))) {
      warned = true;
      if (code !== undefined) deprecationsWarned.add(code);
      internal.process.emitWarning(msg, 'DeprecationWarning', code);
    }
    return new.target ? Reflect.construct(fn, args, new.target) : Reflect.apply(fn, this, args);
  }
  Object.setPrototypeOf(deprecated, fn);
  if (fn.prototype) deprecated.prototype = fn.prototype;
  return deprecated;
}

function debuglog(set, cb) {
  const test = () => {
    const v = (internal.process.env.NODE_DEBUG || '').split(/[\s,]+/).filter(Boolean)
      .map((s) => new RegExp(`^${s.replace(/[|\\{}()[\]^$+?.]/g, '\\$&').replace(/\*/g, '.*')}$`, 'i'));
    return v.some((re) => re.test(set));
  };
  let enabled;
  const logger = (...args) => {
    if (enabled === undefined) {
      enabled = test();
      if (enabled && cb) cb(logger);
    }
    if (enabled) nx.write(2, `${set.toUpperCase()} ${internal.process.pid}: ${format(...args)}\n`);
  };
  Object.defineProperty(logger, 'enabled', { get() { if (enabled === undefined) enabled = test(); return enabled; } });
  return logger;
}

// ── Styles ──

function styleText(format_, text, { validateStream = true, stream = internal.process.stdout } = {}) {
  internal.validateString(text, 'text');
  const fmts = Array.isArray(format_) ? format_ : [format_];
  let skip = false;
  if (validateStream) {
    const env = internal.process.env;
    skip = !(stream && stream.isTTY) || 'NO_COLOR' in env || env.NODE_DISABLE_COLORS === '1' || env.TERM === 'dumb';
    if (env.FORCE_COLOR !== undefined) skip = env.FORCE_COLOR === '0' || env.FORCE_COLOR === 'false';
  }
  let left = '', right = '';
  for (const key of fmts) {
    if (key === 'none') continue;
    const code = inspect.colors[key];
    if (code === undefined) {
      throw internal.codeError(TypeError, 'ERR_INVALID_ARG_VALUE',
        `The argument 'format' must be one of: ${Object.keys(inspect.colors).map((k) => `'${k}'`).join(', ')}. Received ${inspect(key)}`);
    }
    left += `\u001b[${code[0]}m`;
    right = `\u001b[${code[1]}m${right}`;
  }
  return skip ? text : `${left}${text}${right}`;
}

// ── System errors ──

const errnames = [[-7, 'E2BIG', 'argument list too long'], [-13, 'EACCES', 'permission denied'],
  [-98, 'EADDRINUSE', 'address already in use'], [-99, 'EADDRNOTAVAIL', 'address not available'],
  [-97, 'EAFNOSUPPORT', 'address family not supported'], [-11, 'EAGAIN', 'resource temporarily unavailable'],
  [-3000, 'EAI_ADDRFAMILY', 'address family not supported'], [-3001, 'EAI_AGAIN', 'temporary failure'],
  [-3002, 'EAI_BADFLAGS', 'bad ai_flags value'], [-3013, 'EAI_BADHINTS', 'invalid value for hints'],
  [-3003, 'EAI_CANCELED', 'request canceled'], [-3004, 'EAI_FAIL', 'permanent failure'], [-3005, 'EAI_FAMILY', 'ai_family not supported'],
  [-3006, 'EAI_MEMORY', 'out of memory'], [-3007, 'EAI_NODATA', 'no address'], [-3008, 'EAI_NONAME', 'unknown node or service'],
  [-3009, 'EAI_OVERFLOW', 'argument buffer overflow'], [-3014, 'EAI_PROTOCOL', 'resolved protocol is unknown'],
  [-3010, 'EAI_SERVICE', 'service not available for socket type'], [-3011, 'EAI_SOCKTYPE', 'socket type not supported'],
  [-114, 'EALREADY', 'connection already in progress'], [-9, 'EBADF', 'bad file descriptor'], [-16, 'EBUSY', 'resource busy or locked'],
  [-125, 'ECANCELED', 'operation canceled'], [-4080, 'ECHARSET', 'invalid Unicode character'],
  [-103, 'ECONNABORTED', 'software caused connection abort'], [-111, 'ECONNREFUSED', 'connection refused'],
  [-104, 'ECONNRESET', 'connection reset by peer'], [-89, 'EDESTADDRREQ', 'destination address required'],
  [-17, 'EEXIST', 'file already exists'], [-14, 'EFAULT', 'bad address in system call argument'], [-27, 'EFBIG', 'file too large'],
  [-113, 'EHOSTUNREACH', 'host is unreachable'], [-4, 'EINTR', 'interrupted system call'], [-22, 'EINVAL', 'invalid argument'],
  [-5, 'EIO', 'i/o error'], [-106, 'EISCONN', 'socket is already connected'], [-21, 'EISDIR', 'illegal operation on a directory'],
  [-40, 'ELOOP', 'too many symbolic links encountered'], [-24, 'EMFILE', 'too many open files'], [-90, 'EMSGSIZE', 'message too long'],
  [-36, 'ENAMETOOLONG', 'name too long'], [-100, 'ENETDOWN', 'network is down'], [-101, 'ENETUNREACH', 'network is unreachable'],
  [-23, 'ENFILE', 'file table overflow'], [-105, 'ENOBUFS', 'no buffer space available'], [-19, 'ENODEV', 'no such device'],
  [-2, 'ENOENT', 'no such file or directory'], [-12, 'ENOMEM', 'not enough memory'], [-64, 'ENONET', 'machine is not on the network'],
  [-92, 'ENOPROTOOPT', 'protocol not available'], [-28, 'ENOSPC', 'no space left on device'], [-38, 'ENOSYS', 'function not implemented'],
  [-107, 'ENOTCONN', 'socket is not connected'], [-20, 'ENOTDIR', 'not a directory'], [-39, 'ENOTEMPTY', 'directory not empty'],
  [-88, 'ENOTSOCK', 'socket operation on non-socket'], [-95, 'ENOTSUP', 'operation not supported on socket'],
  [-75, 'EOVERFLOW', 'value too large for defined data type'], [-1, 'EPERM', 'operation not permitted'], [-32, 'EPIPE', 'broken pipe'],
  [-71, 'EPROTO', 'protocol error'], [-93, 'EPROTONOSUPPORT', 'protocol not supported'],
  [-91, 'EPROTOTYPE', 'protocol wrong type for socket'], [-34, 'ERANGE', 'result too large'], [-30, 'EROFS', 'read-only file system'],
  [-108, 'ESHUTDOWN', 'cannot send after transport endpoint shutdown'], [-29, 'ESPIPE', 'invalid seek'], [-3, 'ESRCH', 'no such process'],
  [-110, 'ETIMEDOUT', 'connection timed out'], [-26, 'ETXTBSY', 'text file is busy'], [-18, 'EXDEV', 'cross-device link not permitted'],
  [-4094, 'UNKNOWN', 'unknown error'], [-4095, 'EOF', 'end of file'], [-6, 'ENXIO', 'no such device or address'],
  [-31, 'EMLINK', 'too many links'], [-112, 'EHOSTDOWN', 'host is down'], [-121, 'EREMOTEIO', 'remote I/O error'],
  [-25, 'ENOTTY', 'inappropriate ioctl for device'], [-4028, 'EFTYPE', 'inappropriate file type or format'],
  [-84, 'EILSEQ', 'illegal byte sequence'], [-94, 'ESOCKTNOSUPPORT', 'socket type not supported'], [-61, 'ENODATA', 'no data available'],
  [-49, 'EUNATCH', 'protocol driver not attached'], [-8, 'ENOEXEC', 'exec format error']];
function getSystemErrorName(err) {
  if (typeof err !== 'number') throw internal.argTypeError('err', 'number', err);
  if (err >= 0 || !Number.isSafeInteger(err)) throw internal.outOfRange('err', 'a negative integer', err);
  const e = errnames.find((x) => x[0] === err);
  return e ? e[1] : `Unknown system error ${err}`;
}
function getSystemErrorMap() { return new Map(errnames.map((e) => [e[0], [e[1], e[2]]])); }
function getSystemErrorMessage(err) {
  const e = errnames.find((x) => x[0] === err);
  return e ? e[2] : `Unknown system error ${err}`;
}

function toUSVString(s) { return String(s).toWellFormed(); }

function isDeepStrictEqual(a, b) { return internal.load('internal_comparisons').isDeepStrictEqual(a, b); }

function parseEnv(content) {
  internal.validateString(content, 'content');
  const out = {};
  for (const line of content.split(/\r?\n/)) {
    const m = /^\s*(?:export\s+)?([\w.-]+)\s*=\s*(.*)?\s*$/.exec(line);
    if (!m) continue;
    let v = (m[2] || '').trim();
    if (/^(['"`])[\s\S]*\1$/.test(v)) {
      const q = v[0];
      v = v.slice(1, -1);
      if (q === '"') v = v.replace(/\\n/g, '\n');
    } else {
      v = v.replace(/\s+#.*$/, '');
    }
    out[m[1]] = v;
  }
  return out;
}

function aborted(signal, resource) {
  if (signal.aborted) return Promise.resolve();
  return new Promise((resolve) => signal.addEventListener('abort', () => resolve(), { once: true }));
}

function _extend(target, source) {
  if (source === null || typeof source !== 'object') return target;
  for (const k of Object.keys(source)) target[k] = source[k];
  return target;
}

function getCallSites(frames = 10) {
  const raw = nx.errorFrames(new Error()) || '';
  const out = [];
  for (const line of raw.split('\n').slice(1)) {
    const m = /^ {4}at (.*?) \((.*):(\d+):(\d+)\)$/.exec(line);
    if (!m || m[2].startsWith('node:')) continue;
    out.push({ functionName: m[1] === '<anonymous>' || m[1] === '__nx_cjs' ? '' : m[1], scriptName: m[2], lineNumber: +m[3], column: +m[4], columnNumber: +m[4] });
    if (out.length >= frames) break;
  }
  return out;
}

function isBoolean(v) { return typeof v === 'boolean'; }
function isBuffer(v) { return require('buffer').Buffer.isBuffer(v); }
function isNull(v) { return v === null; }
function isNullOrUndefined(v) { return v == null; }
function isNumber(v) { return typeof v === 'number'; }
function isString(v) { return typeof v === 'string'; }
function isSymbol(v) { return typeof v === 'symbol'; }
function isUndefined(v) { return v === undefined; }
function isObject(v) { return v !== null && typeof v === 'object'; }
function isError(e) { return types.isNativeError(e) || e instanceof Error; }
function isFunction(v) { return typeof v === 'function'; }
function isPrimitive(v) { return v === null || (typeof v !== 'object' && typeof v !== 'function'); }
function log(...args) {
  const d = new Date();
  const pad = (n) => String(n).padStart(2, '0');
  const months = ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec'];
  internal.process.stdout.write(`${d.getDate()} ${months[d.getMonth()]} ${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())} - ${format(...args)}\n`);
}

// Errors as libuv's would be made, their stack starting at the caller.
function _errnoException(...args) {
  const { ErrnoException } = require('internal/errors');
  const limit = Error.stackTraceLimit;
  Error.stackTraceLimit = 0;
  const e = new ErrnoException(...args);
  Error.stackTraceLimit = limit;
  Error.captureStackTrace(e, _errnoException);
  return e;
}

function _exceptionWithHostPort(...args) {
  const { ExceptionWithHostPort } = require('internal/errors');
  const limit = Error.stackTraceLimit;
  Error.stackTraceLimit = 0;
  const e = new ExceptionWithHostPort(...args);
  Error.stackTraceLimit = limit;
  Error.captureStackTrace(e, _exceptionWithHostPort);
  return e;
}

module.exports = {
  _errnoException,
  _exceptionWithHostPort,
  _extend: deprecate(_extend, 'The `util._extend` API is deprecated. Please use Object.assign() instead.', 'DEP0060'),
  callbackify,
  debug: debuglog,
  debuglog,
  deprecate,
  format,
  styleText,
  formatWithOptions,
  getCallSite: deprecate(getCallSites, 'The `util.getCallSite` API has been renamed to `util.getCallSites()`.', 'ExperimentalWarning'),
  getCallSites,
  getSystemErrorMap,
  getSystemErrorName,
  getSystemErrorMessage,
  inherits,
  inspect,
  isArray: deprecate(Array.isArray, 'The `util.isArray` API is deprecated. Please use `Array.isArray()` instead.', 'DEP0044'),
  isBoolean: deprecate(isBoolean, 'The `util.isBoolean` API is deprecated.  Please use `typeof arg === "boolean"` instead.', 'DEP0045'),
  isBuffer: deprecate(isBuffer, 'The `util.isBuffer` API is deprecated. Please use `Buffer.isBuffer()` instead.', 'DEP0046'),
  isDeepStrictEqual,
  isNull: deprecate(isNull, 'The `util.isNull` API is deprecated. Please use `arg === null` instead.', 'DEP0050'),
  isNullOrUndefined: deprecate(isNullOrUndefined, 'The `util.isNullOrUndefined` API is deprecated. '
    + 'Please use `arg === null || arg === undefined` instead.', 'DEP0051'),
  isNumber: deprecate(isNumber, 'The `util.isNumber` API is deprecated. Please use `typeof arg === "number"` instead.', 'DEP0052'),
  isString: deprecate(isString, 'The `util.isString` API is deprecated.  Please use `typeof arg === "string"` instead.', 'DEP0056'),
  isSymbol: deprecate(isSymbol, 'The `util.isSymbol` API is deprecated.  Please use `arg === "symbol"` instead.', 'DEP0057'),
  isUndefined: deprecate(isUndefined, 'The `util.isUndefined` API is deprecated. Please use `arg === undefined` instead.', 'DEP0058'),
  isRegExp: deprecate(types.isRegExp, 'The `util.isRegExp` API is deprecated. Please use `arg instanceof RegExp` instead.', 'DEP0055'),
  isObject: deprecate(isObject, 'The `util.isObject` API is deprecated. '
    + 'Please use `arg !== null && typeof arg === "object"` instead.', 'DEP0053'),
  isDate: deprecate(types.isDate, 'The `util.isDate` API is deprecated.  Please use `arg instanceof Date` instead.', 'DEP0047'),
  isError: deprecate(isError, 'The `util.isError` API is deprecated. '
    + 'Please use `ObjectPrototypeToString(e) === "[object Error]" || e instanceof Error` instead.', 'DEP0048'),
  isFunction: deprecate(isFunction, 'The `util.isFunction` API is deprecated.  Please use `typeof arg === "function"` instead.', 'DEP0049'),
  isPrimitive: deprecate(isPrimitive, 'The `util.isPrimitive` API is deprecated. '
    + 'Please use `arg === null || (typeof arg !== "object" && typeof arg !== "function")` instead.', 'DEP0054'),
  log: deprecate(log, 'The `util.log API is deprecated. '
    + 'Please use console.log() with a custom formatter or a third-party logger instead.', 'DEP0059'),
  promisify,
  stripVTControlCharacters,
  toUSVString,
  transferableAbortSignal: (s) => s,
  transferableAbortController: () => new AbortController(),
  aborted,
  types,
  parseEnv,
  parseArgs: (config) => internal.load('internal_parse_args').parseArgs(config),
  TextDecoder,
  TextEncoder,
};
Object.defineProperty(module.exports, 'MIMEType', { enumerable: true, get: () => internal.load('internal_mime').MIMEType });
Object.defineProperty(module.exports, 'MIMEParams', { enumerable: true, get: () => internal.load('internal_mime').MIMEParams });
Object.defineProperty(module.exports, 'diff', {
  enumerable: true, configurable: true, writable: true,
  // A Myers diff of two strings or arrays of strings: [op, value] pairs, op
  // 0 for both, 1 for actual only, -1 for expected only.
  value: function diff(actual, expected) {
    if (actual === expected) return [];
    const { validateString, validateStringArray } = require('internal/validators');
    for (const [v, name] of [[actual, 'actual'], [expected, 'expected']]) {
      if (Array.isArray(v)) validateStringArray(v, name);
      else validateString(v, name);
    }
    return internal.load('internal_assert_myers_diff').myersDiff(actual, expected).reverse();
  },
});
Object.defineProperty(module.exports, 'setTraceSigInt', {
  enumerable: true, configurable: true, writable: true,
  // The trace printed on Ctrl+C: there is no Ctrl+C for a command here.
  value: function setTraceSigInt(enable) {},
});
