// node:crypto on the console: the hashes the app has (MD5, SHA-1, SHA-2),
// HMAC, PBKDF2, HKDF and scrypt built on them, random numbers, and the
// matching part of Web Crypto. There is no OpenSSL here: ciphers, key pairs
// and signatures say they are unavailable.
'use strict';

const { Buffer } = require('buffer');
const LazyTransform = require('internal/streams/lazy_transform');
const {
  codes: {
    ERR_CRYPTO_HASH_FINALIZED, ERR_CRYPTO_INVALID_DIGEST, ERR_INVALID_ARG_TYPE, ERR_OUT_OF_RANGE,
    ERR_FEATURE_UNAVAILABLE_ON_PLATFORM, ERR_INVALID_ARG_VALUE, ERR_CRYPTO_SCRYPT_INVALID_PARAMETER,
    ERR_CRYPTO_INVALID_KEY_OBJECT_TYPE, ERR_MISSING_OPTION,
  },
} = require('internal/errors');
const {
  validateString, validateFunction, validateNumber, validateInt32, validateUint32, validateObject, validateInteger,
} = require('internal/validators');
const { isArrayBufferView, isAnyArrayBuffer } = require('internal/util/types');

const nx = internal.nx;

// ── Hash algorithms ──

const algorithms = {
  md5: { block: 64, size: 16 },
  sha1: { block: 64, size: 20 },
  sha224: { block: 64, size: 28 },
  sha256: { block: 64, size: 32 },
  sha384: { block: 128, size: 48 },
  sha512: { block: 128, size: 64 },
};

function normalizeHash(name) {
  if (typeof name !== 'string') return null;
  let n = name.toLowerCase();
  if (n.startsWith('rsa-')) n = n.slice(4);
  n = n.replace(/withrsaencryption$/, '').replace(/^ssl3-/, '');
  if (n === 'sha-1') n = 'sha1';
  else if (/^sha-(224|256|384|512)$/.test(n)) n = n.replace('-', '');
  return Object.prototype.hasOwnProperty.call(algorithms, n) ? n : null;
}

function digestOf(alg, bytes) {
  return new Uint8Array(nx.hash(alg, bytes));
}

function concatBytes(list) {
  let len = 0;
  for (const b of list) len += b.length;
  const out = new Uint8Array(len);
  let at = 0;
  for (const b of list) {
    out.set(b, at);
    at += b.length;
  }
  return out;
}

// The bytes of a string or a view, copied so later writes to it don't count.
function bytesOf(data, encoding, name = 'data', copy = true) {
  if (typeof data === 'string') {
    return new Uint8Array(Buffer.from(data, encoding && Buffer.isEncoding(encoding) ? encoding : 'utf8'));
  }
  if (isArrayBufferView(data)) {
    const v = new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
    return copy ? v.slice() : v;
  }
  throw new ERR_INVALID_ARG_TYPE(name, ['string', 'Buffer', 'TypedArray', 'DataView'], data);
}

// A key or password: a string, a view, an ArrayBuffer or a secret KeyObject.
function keyBytes(key, name, encoding) {
  if (key instanceof KeyObject) {
    if (key.type !== 'secret') throw new ERR_CRYPTO_INVALID_KEY_OBJECT_TYPE(key.type, 'secret');
    return key[kKeyData].slice();
  }
  if (isAnyArrayBuffer(key)) return new Uint8Array(key).slice();
  if (typeof key === 'string' || isArrayBufferView(key)) return bytesOf(key, encoding, name);
  throw new ERR_INVALID_ARG_TYPE(name, ['ArrayBuffer', 'Buffer', 'TypedArray', 'DataView', 'string', 'KeyObject'], key);
}

function encodeOut(bytes, encoding) {
  const buf = Buffer.from(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  if (encoding && encoding !== 'buffer' && Buffer.isEncoding(encoding)) return buf.toString(encoding);
  return buf;
}

// HMAC from the one-shot hash: the pads are made once.
function hmacFor(alg, key) {
  const { block } = algorithms[alg];
  if (key.length > block) key = digestOf(alg, key);
  const ipad = new Uint8Array(block), opad = new Uint8Array(block);
  for (let i = 0; i < block; i++) {
    const k = i < key.length ? key[i] : 0;
    ipad[i] = k ^ 0x36;
    opad[i] = k ^ 0x5c;
  }
  const size = algorithms[alg].size;
  const outer = new Uint8Array(block + size);
  outer.set(opad, 0);
  return (...parts) => {
    const inner = digestOf(alg, concatBytes([ipad, ...parts]));
    outer.set(inner, block);
    return digestOf(alg, outer);
  };
}

// ── Hash and Hmac ──

const kHandle = Symbol('kHandle');
const kState = Symbol('kState');
const kFinalized = Symbol('kFinalized');

// The handle Node keeps in C++; here the bytes waiting to be hashed.
const handles = new WeakMap();
const HashHandle = class Hash {
  constructor(alg, chunks) {
    handles.set(this, { alg, chunks: chunks || [] });
  }
};
const HmacHandle = class Hmac {
  constructor(alg, key) {
    handles.set(this, { alg, mac: hmacFor(alg, key), chunks: [] });
  }
};

function Hash(algorithm, options) {
  if (!(this instanceof Hash)) return new Hash(algorithm, options);
  const isCopy = algorithm instanceof HashHandle;
  if (!isCopy) validateString(algorithm, 'algorithm');
  const xofLen = typeof options === 'object' && options !== null ? options.outputLength : undefined;
  if (xofLen !== undefined) validateUint32(xofLen, 'options.outputLength');
  if (isCopy) {
    this[kHandle] = algorithm;
  } else {
    const alg = normalizeHash(algorithm);
    if (!alg) throw new Error('Digest method not supported');
    if (xofLen !== undefined && xofLen !== algorithms[alg].size) {
      const err = new Error('Unsupported XOF output length');
      throw err;
    }
    this[kHandle] = new HashHandle(alg);
  }
  this[kState] = { [kFinalized]: false };
  LazyTransform.call(this, options);
}
Object.setPrototypeOf(Hash.prototype, LazyTransform.prototype);
Object.setPrototypeOf(Hash, LazyTransform);

Hash.prototype.copy = function copy(options) {
  if (this[kState][kFinalized]) throw new ERR_CRYPTO_HASH_FINALIZED();
  const h = handles.get(this[kHandle]);
  return new Hash(new HashHandle(h.alg, h.chunks.slice()), options);
};

Hash.prototype._transform = function _transform(chunk, encoding, callback) {
  handles.get(this[kHandle]).chunks.push(bytesOf(chunk, encoding));
  callback();
};

Hash.prototype._flush = function _flush(callback) {
  const h = handles.get(this[kHandle]);
  this.push(Buffer.from(digestOf(h.alg, concatBytes(h.chunks))));
  callback();
};

Hash.prototype.update = function update(data, encoding) {
  if (this[kState][kFinalized]) throw new ERR_CRYPTO_HASH_FINALIZED();
  if (typeof data !== 'string' && !isArrayBufferView(data)) {
    throw new ERR_INVALID_ARG_TYPE('data', ['string', 'Buffer', 'TypedArray', 'DataView'], data);
  }
  const h = handles.get(this[kHandle]);
  h.chunks.push(bytesOf(data, encoding));
  // Fold the small pieces together now and then.
  if (h.chunks.length > 64) h.chunks = [concatBytes(h.chunks)];
  return this;
};

Hash.prototype.digest = function digest(outputEncoding) {
  if (this[kState][kFinalized]) throw new ERR_CRYPTO_HASH_FINALIZED();
  this[kState][kFinalized] = true;
  const h = handles.get(this[kHandle]);
  const d = digestOf(h.alg, concatBytes(h.chunks));
  h.chunks = [];
  return encodeOut(d, outputEncoding);
};

function Hmac(hmac, key, options) {
  if (!(this instanceof Hmac)) return new Hmac(hmac, key, options);
  validateString(hmac, 'hmac');
  const encoding = options && options.encoding;
  const k = keyBytes(key, 'key', encoding);
  const alg = normalizeHash(hmac);
  if (!alg) throw new ERR_CRYPTO_INVALID_DIGEST(hmac);
  this[kHandle] = new HmacHandle(alg, k);
  this[kState] = { [kFinalized]: false };
  LazyTransform.call(this, options);
}
Object.setPrototypeOf(Hmac.prototype, LazyTransform.prototype);
Object.setPrototypeOf(Hmac, LazyTransform);

Hmac.prototype.update = Hash.prototype.update;
Hmac.prototype.digest = function digest(outputEncoding) {
  const state = this[kState];
  if (state[kFinalized]) return encodeOut(new Uint8Array(0), outputEncoding);
  state[kFinalized] = true;
  const h = handles.get(this[kHandle]);
  const d = h.mac(concatBytes(h.chunks));
  h.chunks = [];
  return encodeOut(d, outputEncoding);
};
Hmac.prototype._flush = function _flush(callback) {
  this.push(this.digest());
  callback();
};
Hmac.prototype._transform = Hash.prototype._transform;

function createHash(algorithm, options) {
  return new Hash(algorithm, options);
}

function createHmac(hmac, key, options) {
  return new Hmac(hmac, key, options);
}

function hash(algorithm, input, outputEncoding = 'hex') {
  validateString(algorithm, 'algorithm');
  if (typeof input !== 'string' && !isArrayBufferView(input)) {
    throw new ERR_INVALID_ARG_TYPE('input', ['Buffer', 'TypedArray', 'DataView', 'string'], input);
  }
  let normalized = outputEncoding;
  if (typeof outputEncoding !== 'string' || !(outputEncoding === 'buffer' || Buffer.isEncoding(outputEncoding))) {
    throw new ERR_INVALID_ARG_VALUE('outputEncoding', outputEncoding);
  }
  const alg = normalizeHash(algorithm);
  if (!alg) throw new Error('Digest method not supported');
  const d = digestOf(alg, bytesOf(input, 'utf8', 'input', false));
  return encodeOut(d, normalized);
}

function getHashes() {
  return [
    'RSA-MD5', 'RSA-SHA1', 'RSA-SHA224', 'RSA-SHA256', 'RSA-SHA384', 'RSA-SHA512', 'md5', 'md5WithRSAEncryption', 'sha1',
    'sha1WithRSAEncryption', 'sha224', 'sha224WithRSAEncryption', 'sha256', 'sha256WithRSAEncryption', 'sha384',
    'sha384WithRSAEncryption', 'sha512', 'sha512WithRSAEncryption', 'ssl3-md5', 'ssl3-sha1',
  ];
}

// ── Random ──

const kMaxLength = 2 ** 31 - 1;
const kMaxPossibleLength = Math.min(kMaxLength, 2 ** 32 - 1);

function assertSize(size, elementSize, offset, length) {
  validateNumber(size, 'size');
  size *= elementSize;
  if (Number.isNaN(size) || size > kMaxPossibleLength || size < 0) {
    throw new ERR_OUT_OF_RANGE('size', `>= 0 && <= ${kMaxPossibleLength}`, size);
  }
  if (size + offset > length) throw new ERR_OUT_OF_RANGE('size + offset', `<= ${length}`, size + offset);
  return size >>> 0;
}

function assertOffset(offset, elementSize, length) {
  validateNumber(offset, 'offset');
  offset *= elementSize;
  const maxLength = Math.min(length, kMaxPossibleLength);
  if (Number.isNaN(offset) || offset > maxLength || offset < 0) {
    throw new ERR_OUT_OF_RANGE('offset', `>= 0 && <= ${maxLength}`, offset);
  }
  return offset >>> 0;
}

function randomBytes(size, callback) {
  validateNumber(size, 'size', 0, kMaxLength);
  if (callback !== undefined) validateFunction(callback, 'callback');
  const buf = Buffer.from(nx.randomBytes(size));
  if (callback === undefined) return buf;
  internal.enqueue(() => callback(null, buf));
}

function randomFillSync(buf, offset = 0, size) {
  if (!isAnyArrayBuffer(buf) && !isArrayBufferView(buf)) {
    throw new ERR_INVALID_ARG_TYPE('buf', ['ArrayBuffer', 'ArrayBufferView'], buf);
  }
  const elementSize = buf.BYTES_PER_ELEMENT || 1;
  offset = assertOffset(offset, elementSize, buf.byteLength);
  if (size === undefined) size = buf.byteLength - offset;
  else size = assertSize(size, elementSize, offset, buf.byteLength);
  if (size === 0) return buf;
  const view = isAnyArrayBuffer(buf) ? new Uint8Array(buf) : new Uint8Array(buf.buffer, buf.byteOffset, buf.byteLength);
  view.set(new Uint8Array(nx.randomBytes(size)), offset);
  return buf;
}

function randomFill(buf, offset, size, callback) {
  if (!isAnyArrayBuffer(buf) && !isArrayBufferView(buf)) {
    throw new ERR_INVALID_ARG_TYPE('buf', ['ArrayBuffer', 'ArrayBufferView'], buf);
  }
  if (typeof offset === 'function') {
    callback = offset;
    offset = 0;
    size = undefined;
  } else if (typeof size === 'function') {
    callback = size;
    size = undefined;
  }
  validateFunction(callback, 'callback');
  randomFillSync(buf, offset, size);
  internal.enqueue(() => callback(null, buf));
}

// Node's rejection sampling over 48 random bits.
const RAND_MAX = 0xFFFF_FFFF_FFFF;
function randomInt(min, max, callback) {
  const minNotSpecified = typeof max === 'undefined' || typeof max === 'function';
  if (minNotSpecified) {
    callback = max;
    max = min;
    min = 0;
  }
  const isSync = typeof callback === 'undefined';
  if (!isSync) validateFunction(callback, 'callback');
  if (!Number.isSafeInteger(min)) throw new ERR_INVALID_ARG_TYPE('min', 'a safe integer', min);
  if (!Number.isSafeInteger(max)) throw new ERR_INVALID_ARG_TYPE('max', 'a safe integer', max);
  if (max <= min) {
    throw new ERR_OUT_OF_RANGE('max', `greater than the value of "min" (${min})`, max);
  }
  const range = max - min;
  if (!(range <= RAND_MAX)) {
    throw new ERR_OUT_OF_RANGE(`max${minNotSpecified ? '' : ' - min'}`, `<= ${RAND_MAX}`, range);
  }
  const randLimit = RAND_MAX - (RAND_MAX % range);
  for (;;) {
    const b = new Uint8Array(nx.randomBytes(6));
    const x = b[0] * 2 ** 40 + b[1] * 2 ** 32 + b[2] * 2 ** 24 + b[3] * 2 ** 16 + b[4] * 2 ** 8 + b[5];
    if (x < randLimit) {
      const n = (x % range) + min;
      if (isSync) return n;
      process.nextTick(callback, undefined, n);
      return;
    }
  }
}

const hexTable = Array.from({ length: 256 }, (_, i) => i.toString(16).padStart(2, '0'));
function randomUUID(options) {
  if (options !== undefined) validateObject(options, 'options');
  const b = new Uint8Array(nx.randomBytes(16));
  b[6] = (b[6] & 0x0f) | 0x40;
  b[8] = (b[8] & 0x3f) | 0x80;
  const h = Array.from(b, (x) => hexTable[x]);
  return `${h.slice(0, 4).join('')}-${h.slice(4, 6).join('')}-${h.slice(6, 8).join('')}-${h.slice(8, 10).join('')}-${h.slice(10).join('')}`;
}

function getRandomValues(data) {
  if (!isArrayBufferView(data) || data instanceof Float32Array || data instanceof Float64Array ||
      data instanceof DataView || (typeof Float16Array !== 'undefined' && data instanceof Float16Array)) {
    throw new DOMException(
      'The data argument must be an integer-type TypedArray', 'TypeMismatchError');
  }
  if (data.byteLength > 65536) {
    throw new DOMException(
      `The ArrayBufferView's byte length (${data.byteLength}) exceeds the number of bytes of entropy available via this API (65536)`,
      'QuotaExceededError');
  }
  randomFillSync(data, 0);
  return data;
}

function timingSafeEqual(buf1, buf2) {
  const types = ['ArrayBuffer', 'Buffer', 'TypedArray', 'DataView'];
  if (!isAnyArrayBuffer(buf1) && !isArrayBufferView(buf1)) throw new ERR_INVALID_ARG_TYPE('buf1', types, buf1);
  if (!isAnyArrayBuffer(buf2) && !isArrayBufferView(buf2)) throw new ERR_INVALID_ARG_TYPE('buf2', types, buf2);
  const a = isAnyArrayBuffer(buf1) ? new Uint8Array(buf1) : new Uint8Array(buf1.buffer, buf1.byteOffset, buf1.byteLength);
  const b = isAnyArrayBuffer(buf2) ? new Uint8Array(buf2) : new Uint8Array(buf2.buffer, buf2.byteOffset, buf2.byteLength);
  if (a.length !== b.length) {
    const err = new RangeError('Input buffers must have the same byte length');
    err.code = 'ERR_CRYPTO_TIMING_SAFE_EQUAL_LENGTH';
    throw err;
  }
  let diff = 0;
  for (let i = 0; i < a.length; i++) diff |= a[i] ^ b[i];
  return diff === 0;
}

// ── Key derivation ──

function invalidKeylen() {
  const err = new RangeError('Invalid key length');
  err.code = 'ERR_CRYPTO_INVALID_KEYLEN';
  return err;
}

function pbkdf2Bytes(password, salt, iterations, keylen, alg) {
  const mac = hmacFor(alg, password);
  const size = algorithms[alg].size;
  const out = new Uint8Array(keylen);
  const counter = new Uint8Array(4);
  for (let block = 1, at = 0; at < keylen; block++) {
    counter[0] = block >>> 24;
    counter[1] = block >>> 16;
    counter[2] = block >>> 8;
    counter[3] = block;
    let u = mac(salt, counter);
    const t = u.slice();
    for (let i = 1; i < iterations; i++) {
      u = mac(u);
      for (let j = 0; j < size; j++) t[j] ^= u[j];
    }
    const take = Math.min(size, keylen - at);
    out.set(t.subarray(0, take), at);
    at += take;
  }
  return out;
}

function checkPbkdf2(password, salt, iterations, keylen, digest) {
  validateString(digest, 'digest');
  password = keyBytes(password, 'password');
  salt = keyBytes(salt, 'salt');
  validateInt32(iterations, 'iterations', 1);
  validateInt32(keylen, 'keylen', 0);
  const alg = normalizeHash(digest);
  if (!alg) throw new ERR_CRYPTO_INVALID_DIGEST(digest);
  return { password, salt, iterations, keylen, alg };
}

function pbkdf2Sync(password, salt, iterations, keylen, digest) {
  const o = checkPbkdf2(password, salt, iterations, keylen, digest);
  return Buffer.from(pbkdf2Bytes(o.password, o.salt, o.iterations, o.keylen, o.alg).buffer);
}

function pbkdf2(password, salt, iterations, keylen, digest, callback) {
  if (typeof digest === 'function') {
    callback = digest;
    digest = undefined;
  }
  const o = checkPbkdf2(password, salt, iterations, keylen, digest);
  validateFunction(callback, 'callback');
  internal.enqueue(() => {
    const key = Buffer.from(pbkdf2Bytes(o.password, o.salt, o.iterations, o.keylen, o.alg).buffer);
    callback(null, key);
  });
}

function hkdfBytes(alg, ikm, salt, info, length) {
  const size = algorithms[alg].size;
  const prk = hmacFor(alg, salt.length ? salt : new Uint8Array(size))(ikm);
  const mac = hmacFor(alg, prk);
  const out = new Uint8Array(length);
  let prev = new Uint8Array(0);
  for (let i = 1, at = 0; at < length; i++) {
    prev = mac(prev, info, new Uint8Array([i]));
    const take = Math.min(size, length - at);
    out.set(prev.subarray(0, take), at);
    at += take;
  }
  return out;
}

function checkHkdf(digest, ikm, salt, info, length) {
  validateString(digest, 'digest');
  ikm = keyBytes(ikm, 'ikm');
  salt = keyBytes(salt, 'salt');
  info = keyBytes(info, 'info');
  validateInteger(length, 'length', 0, kMaxLength);
  if (info.byteLength > 1024) {
    throw new ERR_OUT_OF_RANGE('info', 'must not contain more than 1024 bytes', info.byteLength);
  }
  const alg = normalizeHash(digest);
  if (!alg) throw new ERR_CRYPTO_INVALID_DIGEST(digest);
  if (length > algorithms[alg].size * 255) throw invalidKeylen();
  return { alg, ikm, salt, info, length };
}

function hkdfSync(digest, ikm, salt, info, length) {
  const o = checkHkdf(digest, ikm, salt, info, length);
  return hkdfBytes(o.alg, o.ikm, o.salt, o.info, o.length).buffer;
}

function hkdf(digest, ikm, salt, info, length, callback) {
  const o = checkHkdf(digest, ikm, salt, info, length);
  validateFunction(callback, 'callback');
  internal.enqueue(() => callback(null, hkdfBytes(o.alg, o.ikm, o.salt, o.info, o.length).buffer));
}

// scrypt (RFC 7914): ROMix (native, nx.scryptMix) between two PBKDF2s.
function scryptBytes(password, salt, N, r, p, keylen) {
  const B = pbkdf2Bytes(password, salt, 1, p * 128 * r, 'sha256');
  return pbkdf2Bytes(password, new Uint8Array(nx.scryptMix(B, N, r)), 1, keylen, 'sha256');
}

const defaultScrypt = { N: 16384, r: 8, p: 1, maxmem: 32 << 20 };
function checkScrypt(password, salt, keylen, options) {
  password = keyBytes(password, 'password');
  salt = keyBytes(salt, 'salt');
  validateInt32(keylen, 'keylen', 0);
  let { N, r, p, maxmem } = defaultScrypt;
  if (options && options !== defaultScrypt) {
    const has = (k) => options[k] !== undefined;
    if (has('N')) N = options.N;
    if (has('cost')) {
      if (has('N')) throw new ERR_INCOMPATIBLE_OPTION_PAIR('N', 'cost');
      N = options.cost;
    }
    if (has('r')) r = options.r;
    if (has('blockSize')) {
      if (has('r')) throw new ERR_INCOMPATIBLE_OPTION_PAIR('r', 'blockSize');
      r = options.blockSize;
    }
    if (has('p')) p = options.p;
    if (has('parallelization')) {
      if (has('p')) throw new ERR_INCOMPATIBLE_OPTION_PAIR('p', 'parallelization');
      p = options.parallelization;
    }
    if (has('maxmem')) maxmem = options.maxmem;
    validateUint32(N, 'N');
    validateUint32(r, 'r');
    validateUint32(p, 'p');
    validateNumber(maxmem, 'maxmem', 0);
  }
  if (N < 2 || (N & (N - 1)) !== 0 || r < 1 || p < 1 || p > ((2 ** 30 - 1) / r) || 128 * N * r > maxmem) {
    throw new ERR_CRYPTO_SCRYPT_INVALID_PARAMETER();
  }
  return { password, salt, keylen, N, r, p };
}
const { ERR_INCOMPATIBLE_OPTION_PAIR } = require('internal/errors').codes;

function scryptSync(password, salt, keylen, options = defaultScrypt) {
  const o = checkScrypt(password, salt, keylen, options);
  return Buffer.from(scryptBytes(o.password, o.salt, o.N, o.r, o.p, o.keylen).buffer);
}

function scrypt(password, salt, keylen, options, callback = defaultScrypt) {
  if (callback === defaultScrypt) {
    callback = options;
    options = defaultScrypt;
  }
  const o = checkScrypt(password, salt, keylen, options);
  validateFunction(callback, 'callback');
  internal.enqueue(() => callback(null, Buffer.from(scryptBytes(o.password, o.salt, o.N, o.r, o.p, o.keylen).buffer)));
}

// ── Keys ──

const kKeyData = Symbol('kKeyData');
const kKeyType = Symbol('kKeyType');

class KeyObject {
  constructor(type, handle) {
    if (type !== 'secret' && type !== 'public' && type !== 'private') throw new ERR_INVALID_ARG_VALUE('type', type);
    this[kKeyType] = type;
    Object.defineProperty(this, kKeyData, { value: handle, enumerable: false });
  }
  get type() { return this[kKeyType]; }
  static from(key) {
    if (!(key instanceof CryptoKey)) throw new ERR_INVALID_ARG_TYPE('key', 'CryptoKey', key);
    return key[kKeyObject];
  }
  equals(otherKeyObject) {
    if (!(otherKeyObject instanceof KeyObject)) throw new ERR_INVALID_ARG_TYPE('otherKeyObject', 'KeyObject', otherKeyObject);
    if (otherKeyObject.type !== this.type) return false;
    const a = this[kKeyData], b = otherKeyObject[kKeyData];
    return a.length === b.length && timingSafeEqual(a, b);
  }
}

class SecretKeyObject extends KeyObject {
  constructor(data) {
    super('secret', data);
  }
  get symmetricKeySize() { return this[kKeyData].length; }
  export(options) {
    if (options !== undefined) {
      validateObject(options, 'options');
      if (options.format === 'jwk') return { kty: 'oct', k: Buffer.from(this[kKeyData]).toString('base64url') };
      if (options.format !== undefined && options.format !== 'buffer') {
        throw new ERR_INVALID_ARG_VALUE('options.format', options.format, 'must be one of: undefined, \'buffer\', \'jwk\'');
      }
    }
    return Buffer.from(this[kKeyData]);
  }
}

function createSecretKey(key, encoding) {
  if (typeof key === 'string') key = Buffer.from(key, encoding);
  else if (!isAnyArrayBuffer(key) && !isArrayBufferView(key)) {
    throw new ERR_INVALID_ARG_TYPE('key', ['ArrayBuffer', 'Buffer', 'TypedArray', 'DataView', 'string'], key);
  }
  return new SecretKeyObject(isAnyArrayBuffer(key) ? new Uint8Array(key).slice() : bytesOf(key, undefined, 'key'));
}

function generateKeySync(type, options) {
  validateString(type, 'type');
  validateObject(options, 'options');
  const { length } = options;
  if (type === 'hmac') validateInteger(length, 'options.length', 8, 2 ** 31 - 1);
  else if (type === 'aes') {
    if (length !== 128 && length !== 192 && length !== 256) {
      throw new ERR_INVALID_ARG_VALUE('options.length', length, 'must be one of: 128, 192, 256');
    }
  } else throw new ERR_INVALID_ARG_VALUE('type', type, 'must be a supported key type');
  return new SecretKeyObject(new Uint8Array(nx.randomBytes(Math.floor(length / 8))));
}

function generateKey(type, options, callback) {
  validateFunction(callback, 'callback');
  const key = generateKeySync(type, options);
  internal.enqueue(() => callback(null, key));
}

// ── What needs OpenSSL ──

function unavailable(what) {
  return function () {
    throw new ERR_FEATURE_UNAVAILABLE_ON_PLATFORM(`crypto.${what}`);
  };
}
function UnavailableClass(name) {
  const C = {
    [name]: class {
      constructor() {
        throw new ERR_FEATURE_UNAVAILABLE_ON_PLATFORM(`crypto.${name}`);
      }
    },
  }[name];
  return C;
}

const constants = {
  OPENSSL_VERSION_NUMBER: 0,
  SSL_OP_ALL: 2147485776, SSL_OP_ALLOW_NO_DHE_KEX: 1024, SSL_OP_ALLOW_UNSAFE_LEGACY_RENEGOTIATION: 262144,
  SSL_OP_CIPHER_SERVER_PREFERENCE: 4194304, SSL_OP_CISCO_ANYCONNECT: 32768, SSL_OP_COOKIE_EXCHANGE: 8192,
  SSL_OP_CRYPTOPRO_TLSEXT_BUG: 2147483648, SSL_OP_DONT_INSERT_EMPTY_FRAGMENTS: 2048, SSL_OP_LEGACY_SERVER_CONNECT: 4,
  SSL_OP_NO_COMPRESSION: 131072, SSL_OP_NO_ENCRYPT_THEN_MAC: 524288, SSL_OP_NO_QUERY_MTU: 4096,
  SSL_OP_NO_RENEGOTIATION: 1073741824, SSL_OP_NO_SESSION_RESUMPTION_ON_RENEGOTIATION: 65536, SSL_OP_NO_SSLv2: 0,
  SSL_OP_NO_SSLv3: 33554432, SSL_OP_NO_TICKET: 16384, SSL_OP_NO_TLSv1: 67108864, SSL_OP_NO_TLSv1_1: 268435456,
  SSL_OP_NO_TLSv1_2: 134217728, SSL_OP_NO_TLSv1_3: 536870912, SSL_OP_PRIORITIZE_CHACHA: 2097152,
  SSL_OP_TLS_ROLLBACK_BUG: 8388608, ENGINE_METHOD_RSA: 1, ENGINE_METHOD_DSA: 2, ENGINE_METHOD_DH: 4,
  ENGINE_METHOD_RAND: 8, ENGINE_METHOD_EC: 2048, ENGINE_METHOD_CIPHERS: 64, ENGINE_METHOD_DIGESTS: 128,
  ENGINE_METHOD_PKEY_METHS: 512, ENGINE_METHOD_PKEY_ASN1_METHS: 1024, ENGINE_METHOD_ALL: 65535, ENGINE_METHOD_NONE: 0,
  DH_CHECK_P_NOT_SAFE_PRIME: 2, DH_CHECK_P_NOT_PRIME: 1, DH_UNABLE_TO_CHECK_GENERATOR: 4, DH_NOT_SUITABLE_GENERATOR: 8,
  RSA_PKCS1_PADDING: 1, RSA_NO_PADDING: 3, RSA_PKCS1_OAEP_PADDING: 4, RSA_X931_PADDING: 5, RSA_PKCS1_PSS_PADDING: 6,
  RSA_PSS_SALTLEN_DIGEST: -1, RSA_PSS_SALTLEN_MAX_SIGN: -2, RSA_PSS_SALTLEN_AUTO: -2,
  defaultCoreCipherList: require('internal/options').getOptionValue('--tls-cipher-list'),
  TLS1_VERSION: 769, TLS1_1_VERSION: 770, TLS1_2_VERSION: 771, TLS1_3_VERSION: 772,
  POINT_CONVERSION_COMPRESSED: 2, POINT_CONVERSION_UNCOMPRESSED: 4, POINT_CONVERSION_HYBRID: 6,
};
// As lib/crypto.js adds it: the default list, --tls-cipher-list's.
constants.defaultCipherList = constants.defaultCoreCipherList;

// ── Web Crypto ──

const kKeyObject = Symbol('kKeyObject');
const kAlgorithm = Symbol('kAlgorithm');
const kExtractable = Symbol('kExtractable');
const kUsages = Symbol('kUsages');
const kConstruct = Symbol('kConstruct');

class CryptoKey {
  constructor(token) {
    if (token !== kConstruct) throw new TypeError('Illegal constructor');
  }
  get type() { return this[kKeyObject].type; }
  get extractable() { return this[kExtractable]; }
  get algorithm() { return this[kAlgorithm]; }
  get usages() { return this[kUsages].slice(); }
  get [Symbol.toStringTag]() { return 'CryptoKey'; }
}

function newCryptoKey(keyObject, algorithm, extractable, usages) {
  const key = new CryptoKey(kConstruct);
  Object.defineProperty(key, kKeyObject, { value: keyObject });
  key[kAlgorithm] = algorithm;
  key[kExtractable] = extractable;
  key[kUsages] = usages;
  return key;
}

const webHashes = { 'SHA-1': 'sha1', 'SHA-256': 'sha256', 'SHA-384': 'sha384', 'SHA-512': 'sha512' };
function webHashName(h) {
  const name = typeof h === 'string' ? h : h && h.name;
  for (const k of Object.keys(webHashes)) if (typeof name === 'string' && k.toLowerCase() === name.toLowerCase()) return k;
  throw new DOMException('Unrecognized algorithm name', 'NotSupportedError');
}

function normalizeAlgorithm(alg) {
  if (typeof alg === 'string') alg = { name: alg };
  if (!alg || typeof alg !== 'object' || typeof alg.name !== 'string') {
    throw new DOMException('Algorithm: Unrecognized name', 'NotSupportedError');
  }
  const known = ['SHA-1', 'SHA-256', 'SHA-384', 'SHA-512', 'HMAC', 'PBKDF2', 'HKDF'];
  const name = known.find((k) => k.toLowerCase() === alg.name.toLowerCase());
  if (!name) throw new DOMException('Unrecognized algorithm name', 'NotSupportedError');
  return { ...alg, name };
}

function bufferSourceBytes(data, name = 'data') {
  if (isAnyArrayBuffer(data)) return new Uint8Array(data).slice();
  if (isArrayBufferView(data)) return new Uint8Array(data.buffer, data.byteOffset, data.byteLength).slice();
  throw new ERR_INVALID_ARG_TYPE(name, ['ArrayBuffer', 'Buffer', 'TypedArray', 'DataView'], data);
}

// Node hands digests, signatures and derivations to its thread pool: they
// settle on a later turn of the loop.
function job(fn) {
  return new Promise((resolve, reject) => internal.enqueue(() => {
    try {
      resolve(fn());
    } catch (e) {
      reject(e);
    }
  }));
}

function checkUsages(key, usage) {
  if (!key[kUsages].includes(usage)) {
    throw new DOMException(`Unable to use this key to ${usage}`, 'InvalidAccessError');
  }
}

class SubtleCrypto {
  constructor(token) {
    if (token !== kConstruct) throw new TypeError('Illegal constructor');
  }
  async digest(algorithm, data) {
    const alg = normalizeAlgorithm(algorithm);
    if (!webHashes[alg.name]) throw new DOMException('Unrecognized algorithm name', 'NotSupportedError');
    const bytes = bufferSourceBytes(data);
    return job(() => digestOf(webHashes[alg.name], bytes).buffer);
  }
  async importKey(format, keyData, algorithm, extractable, keyUsages) {
    const alg = normalizeAlgorithm(algorithm);
    let bytes;
    if (format === 'raw') bytes = bufferSourceBytes(keyData, 'keyData');
    else if (format === 'jwk' && keyData && keyData.kty === 'oct' && typeof keyData.k === 'string') {
      bytes = new Uint8Array(Buffer.from(keyData.k, 'base64url'));
    } else {
      throw new DOMException(`Unable to import ${alg.name} key with format ${format}`, 'NotSupportedError');
    }
    const usages = Array.from(keyUsages || []);
    if (alg.name === 'HMAC') {
      const hashName = webHashName(alg.hash);
      for (const u of usages) {
        if (u !== 'sign' && u !== 'verify') throw new DOMException('Unsupported key usage for an HMAC key', 'SyntaxError');
      }
      const length = alg.length ?? bytes.length * 8;
      return newCryptoKey(new SecretKeyObject(bytes), { name: 'HMAC', hash: { name: hashName }, length }, !!extractable, usages);
    }
    if (alg.name === 'PBKDF2' || alg.name === 'HKDF') {
      if (extractable) throw new DOMException(`${alg.name} keys are not extractable`, 'SyntaxError');
      for (const u of usages) {
        if (u !== 'deriveKey' && u !== 'deriveBits') {
          throw new DOMException(`Unsupported key usage for a ${alg.name} key`, 'SyntaxError');
        }
      }
      return newCryptoKey(new SecretKeyObject(bytes), { name: alg.name }, false, usages);
    }
    throw new DOMException('Unrecognized algorithm name', 'NotSupportedError');
  }
  async exportKey(format, key) {
    if (!(key instanceof CryptoKey)) throw new ERR_INVALID_ARG_TYPE('key', 'CryptoKey', key);
    if (!key.extractable) throw new DOMException('key is not extractable', 'InvalidAccessException');
    const bytes = key[kKeyObject][kKeyData];
    if (format === 'raw') return bytes.slice().buffer;
    if (format === 'jwk') {
      const alg = key.algorithm;
      const jwk = { key_ops: key.usages, ext: true };
      if (alg.name === 'HMAC') jwk.alg = `HS${alg.hash.name.slice(4)}`;
      jwk.kty = 'oct';
      jwk.k = Buffer.from(bytes).toString('base64url');
      return jwk;
    }
    throw new DOMException(`Unable to export a raw ${key.algorithm.name} key`, 'NotSupportedError');
  }
  async generateKey(algorithm, extractable, keyUsages) {
    const alg = normalizeAlgorithm(algorithm);
    if (alg.name !== 'HMAC') throw new DOMException('Unrecognized algorithm name', 'NotSupportedError');
    const hashName = webHashName(alg.hash);
    const length = alg.length ?? algorithms[webHashes[hashName]].block * 8;
    const bytes = new Uint8Array(nx.randomBytes(Math.ceil(length / 8)));
    return newCryptoKey(new SecretKeyObject(bytes), { name: 'HMAC', hash: { name: hashName }, length }, !!extractable,
                        Array.from(keyUsages || []));
  }
  async sign(algorithm, key, data) {
    const alg = normalizeAlgorithm(algorithm);
    if (alg.name !== 'HMAC' || key.algorithm.name !== 'HMAC') {
      throw new DOMException('Unrecognized algorithm name', 'NotSupportedError');
    }
    checkUsages(key, 'sign');
    const h = webHashes[key.algorithm.hash.name];
    const bytes = bufferSourceBytes(data);
    return job(() => hmacFor(h, key[kKeyObject][kKeyData])(bytes).buffer);
  }
  async verify(algorithm, key, signature, data) {
    const alg = normalizeAlgorithm(algorithm);
    if (alg.name !== 'HMAC' || key.algorithm.name !== 'HMAC') {
      throw new DOMException('Unrecognized algorithm name', 'NotSupportedError');
    }
    checkUsages(key, 'verify');
    const h = webHashes[key.algorithm.hash.name];
    const bytes = bufferSourceBytes(data);
    const sig = bufferSourceBytes(signature, 'signature');
    return job(() => {
      const mac = hmacFor(h, key[kKeyObject][kKeyData])(bytes);
      return sig.length === mac.length && timingSafeEqual(sig, mac);
    });
  }
  async deriveBits(algorithm, baseKey, length) {
    const alg = normalizeAlgorithm(algorithm);
    if (alg.name !== baseKey.algorithm.name) {
      throw new DOMException('Key algorithm mismatch', 'InvalidAccessError');
    }
    checkUsages(baseKey, 'deriveBits');
    if (length === null || length === undefined || length % 8 !== 0) {
      throw new DOMException('length must be a multiple of 8', 'OperationError');
    }
    const secret = baseKey[kKeyObject][kKeyData];
    const h = webHashes[webHashName(alg.hash)];
    if (alg.name === 'PBKDF2') {
      if (!alg.iterations) throw new DOMException('iterations cannot be zero', 'OperationError');
      const salt = bufferSourceBytes(alg.salt, 'algorithm.salt');
      return job(() => pbkdf2Bytes(secret, salt, alg.iterations, length / 8, h).buffer);
    }
    if (alg.name === 'HKDF') {
      const info = bufferSourceBytes(alg.info, 'algorithm.info');
      if (length / 8 > algorithms[h].size * 255) throw new DOMException('The length provided is too large', 'OperationError');
      const salt = bufferSourceBytes(alg.salt, 'algorithm.salt');
      return job(() => hkdfBytes(h, secret, salt, info, length / 8).buffer);
    }
    throw new DOMException('Unrecognized algorithm name', 'NotSupportedError');
  }
  async deriveKey(algorithm, baseKey, derivedKeyAlgorithm, extractable, keyUsages) {
    checkUsages(baseKey, 'deriveKey');
    const target = normalizeAlgorithm(derivedKeyAlgorithm);
    if (target.name !== 'HMAC') throw new DOMException('Unrecognized algorithm name', 'NotSupportedError');
    const hashName = webHashName(target.hash);
    const length = target.length ?? algorithms[webHashes[hashName]].block * 8;
    const tmp = newCryptoKey(baseKey[kKeyObject], baseKey.algorithm, false, ['deriveBits']);
    const bits = await this.deriveBits(algorithm, tmp, length);
    return this.importKey('raw', bits, { name: 'HMAC', hash: hashName, length }, extractable, keyUsages);
  }
  async encrypt() { throw new DOMException('Unrecognized algorithm name', 'NotSupportedError'); }
  async decrypt() { throw new DOMException('Unrecognized algorithm name', 'NotSupportedError'); }
  async wrapKey() { throw new DOMException('Unrecognized algorithm name', 'NotSupportedError'); }
  async unwrapKey() { throw new DOMException('Unrecognized algorithm name', 'NotSupportedError'); }
  get [Symbol.toStringTag]() { return 'SubtleCrypto'; }
}

const subtle = new SubtleCrypto(kConstruct);

class Crypto {
  constructor(token) {
    if (token !== kConstruct) throw new TypeError('Illegal constructor');
  }
  get subtle() { return subtle; }
  getRandomValues(array) { return getRandomValues(array); }
  randomUUID() { return randomUUID(); }
  get [Symbol.toStringTag]() { return 'Crypto'; }
}
const webcrypto = new Crypto(kConstruct);

module.exports = {
  checkPrime: unavailable('checkPrime'),
  checkPrimeSync: unavailable('checkPrimeSync'),
  createCipheriv: unavailable('createCipheriv'),
  createDecipheriv: unavailable('createDecipheriv'),
  createDiffieHellman: unavailable('createDiffieHellman'),
  createDiffieHellmanGroup: unavailable('createDiffieHellmanGroup'),
  createECDH: unavailable('createECDH'),
  createHash,
  createHmac,
  createPrivateKey: unavailable('createPrivateKey'),
  createPublicKey: unavailable('createPublicKey'),
  createSecretKey,
  createSign: unavailable('createSign'),
  createVerify: unavailable('createVerify'),
  diffieHellman: unavailable('diffieHellman'),
  generatePrime: unavailable('generatePrime'),
  generatePrimeSync: unavailable('generatePrimeSync'),
  getCiphers: () => [],
  getCipherInfo: () => undefined,
  getCurves: () => [],
  getDiffieHellman: unavailable('getDiffieHellman'),
  getHashes,
  hkdf,
  hkdfSync,
  pbkdf2,
  pbkdf2Sync,
  generateKeyPair: unavailable('generateKeyPair'),
  generateKeyPairSync: unavailable('generateKeyPairSync'),
  generateKey,
  generateKeySync,
  privateDecrypt: unavailable('privateDecrypt'),
  privateEncrypt: unavailable('privateEncrypt'),
  publicDecrypt: unavailable('publicDecrypt'),
  publicEncrypt: unavailable('publicEncrypt'),
  randomBytes,
  randomFill,
  randomFillSync,
  randomInt,
  randomUUID,
  scrypt,
  scryptSync,
  sign: unavailable('sign'),
  setEngine: unavailable('setEngine'),
  timingSafeEqual,
  getFips: () => 0,
  setFips(val) {
    if (val) throw new ERR_FEATURE_UNAVAILABLE_ON_PLATFORM('crypto.setFips');
  },
  verify: unavailable('verify'),
  hash,
  Certificate: UnavailableClass('Certificate'),
  Cipher: UnavailableClass('Cipher'),
  Cipheriv: UnavailableClass('Cipheriv'),
  Decipher: UnavailableClass('Decipher'),
  Decipheriv: UnavailableClass('Decipheriv'),
  DiffieHellman: UnavailableClass('DiffieHellman'),
  DiffieHellmanGroup: UnavailableClass('DiffieHellmanGroup'),
  ECDH: UnavailableClass('ECDH'),
  Hash,
  Hmac,
  KeyObject,
  Sign: UnavailableClass('Sign'),
  Verify: UnavailableClass('Verify'),
  X509Certificate: UnavailableClass('X509Certificate'),
  secureHeapUsed: () => ({ total: 0, min: 0, used: 0, utilization: 0 }),
  constants,
  webcrypto,
  subtle,
  getRandomValues,
};
// The globals Crypto, CryptoKey and SubtleCrypto (see bootstrap.js).
Object.defineProperty(module.exports, '_webClasses', { value: { Crypto, CryptoKey, SubtleCrypto } });
void ERR_MISSING_OPTION;
