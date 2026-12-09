// internalBinding('crypto') for Node's lib/internal/crypto (romfs/js/node/
// internal_crypto_*.js, Node's own files): its classes, jobs and functions,
// done here in JS on Mbed TLS (src/core/nxsh_crypto.cpp) as Node's C++ does
// them on OpenSSL, with OpenSSL's errors and its ways (what each update()
// gives back, when a check is made, what a second call does).
'use strict';

const nx = internal.nx;
const { Buffer } = require('buffer');
const der = require('internal/crypto_der');
const keys = require('internal/crypto_keyobj');

const {
  KeyObjectHandle, createNativeKeyObjectClass, handleOf, dataOf, isKeyHandle, publicOf, parsePrivate, parsePublicOrPrivate,
  secretData, pkData, rawData, curveByName, curveById, X25519_ID, X448_ID, montgomeryU, bnBytes, bytes, abOf,
  codeError, osslError, kKeyTypeSecret, kKeyTypePublic, kKeyTypePrivate, kKeyFormatDER, kKeyFormatPEM,
  kKeyFormatJWK, kKeyEncodingPKCS1, kKeyEncodingPKCS8, kKeyEncodingSPKI, kKeyEncodingSEC1,
} = keys;

const kCryptoJobAsync = 0;
const kCryptoJobSync = 1;

const constants = {
  OPENSSL_VERSION_NUMBER: 810549392,
  SSL_OP_ALL: 2147485776,
  SSL_OP_ALLOW_NO_DHE_KEX: 1024,
  SSL_OP_ALLOW_UNSAFE_LEGACY_RENEGOTIATION: 262144,
  SSL_OP_CIPHER_SERVER_PREFERENCE: 4194304,
  SSL_OP_CISCO_ANYCONNECT: 32768,
  SSL_OP_COOKIE_EXCHANGE: 8192,
  SSL_OP_CRYPTOPRO_TLSEXT_BUG: 2147483648,
  SSL_OP_DONT_INSERT_EMPTY_FRAGMENTS: 2048,
  SSL_OP_LEGACY_SERVER_CONNECT: 4,
  SSL_OP_NO_COMPRESSION: 131072,
  SSL_OP_NO_ENCRYPT_THEN_MAC: 524288,
  SSL_OP_NO_QUERY_MTU: 4096,
  SSL_OP_NO_RENEGOTIATION: 1073741824,
  SSL_OP_NO_SESSION_RESUMPTION_ON_RENEGOTIATION: 65536,
  SSL_OP_NO_SSLv2: 0,
  SSL_OP_NO_SSLv3: 33554432,
  SSL_OP_NO_TICKET: 16384,
  SSL_OP_NO_TLSv1: 67108864,
  SSL_OP_NO_TLSv1_1: 268435456,
  SSL_OP_NO_TLSv1_2: 134217728,
  SSL_OP_NO_TLSv1_3: 536870912,
  SSL_OP_PRIORITIZE_CHACHA: 2097152,
  SSL_OP_TLS_ROLLBACK_BUG: 8388608,
  ENGINE_METHOD_RSA: 1,
  ENGINE_METHOD_DSA: 2,
  ENGINE_METHOD_DH: 4,
  ENGINE_METHOD_RAND: 8,
  ENGINE_METHOD_EC: 2048,
  ENGINE_METHOD_CIPHERS: 64,
  ENGINE_METHOD_DIGESTS: 128,
  ENGINE_METHOD_PKEY_METHS: 512,
  ENGINE_METHOD_PKEY_ASN1_METHS: 1024,
  ENGINE_METHOD_ALL: 65535,
  ENGINE_METHOD_NONE: 0,
  DH_CHECK_P_NOT_SAFE_PRIME: 2,
  DH_CHECK_P_NOT_PRIME: 1,
  DH_UNABLE_TO_CHECK_GENERATOR: 4,
  DH_NOT_SUITABLE_GENERATOR: 8,
  RSA_PKCS1_PADDING: 1,
  RSA_NO_PADDING: 3,
  RSA_PKCS1_OAEP_PADDING: 4,
  RSA_X931_PADDING: 5,
  RSA_PKCS1_PSS_PADDING: 6,
  RSA_PSS_SALTLEN_DIGEST: -1,
  RSA_PSS_SALTLEN_MAX_SIGN: -2,
  RSA_PSS_SALTLEN_AUTO: -2,
  defaultCoreCipherList: 'TLS_AES_256_GCM_SHA384:TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_GCM_SHA256:' +
    'ECDHE-RSA-AES128-GCM-SHA256:ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES256-GCM-SHA384:' +
    'ECDHE-ECDSA-AES256-GCM-SHA384:DHE-RSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-SHA256:DHE-RSA-AES128-SHA256:' +
    'ECDHE-RSA-AES256-SHA384:DHE-RSA-AES256-SHA384:ECDHE-RSA-AES256-SHA256:DHE-RSA-AES256-SHA256:HIGH:' +
    '!aNULL:!eNULL:!EXPORT:!DES:!RC4:!MD5:!PSK:!SRP:!CAMELLIA',
  TLS1_VERSION: 769,
  TLS1_1_VERSION: 770,
  TLS1_2_VERSION: 771,
  TLS1_3_VERSION: 772,
  POINT_CONVERSION_COMPRESSED: 2,
  POINT_CONVERSION_UNCOMPRESSED: 4,
  POINT_CONVERSION_HYBRID: 6,
};
constants.defaultCipherList = constants.defaultCoreCipherList;

// ── Small things ──

// The encodings Node's C++ takes (ParseEncoding); anything else is the
// default.
function parseEncoding(enc, def) {
  if (typeof enc !== 'string') return def;
  switch (enc.toLowerCase()) {
    case 'utf8': case 'utf-8': return 'utf8';
    case 'ucs2': case 'ucs-2': case 'utf16le': case 'utf-16le': return 'utf16le';
    case 'latin1': case 'binary': return 'latin1';
    case 'ascii': return 'ascii';
    case 'base64': return 'base64';
    case 'base64url': return 'base64url';
    case 'hex': return 'hex';
    case 'buffer': return 'buffer';
  }
  return def;
}

function input(data, enc) {
  if (typeof data === 'string') {
    const e = parseEncoding(enc, 'utf8');
    return Buffer.from(data, e === 'buffer' ? 'utf8' : e);
  }
  return bytes(data);
}

function output(buf, enc) {
  const e = parseEncoding(enc, 'buffer');
  return e === 'buffer' ? buf : buf.toString(e);
}

// A secret key: its bytes, from a handle or from bytes.
function secretBytes(key) {
  if (isKeyHandle(key)) return dataOf(key).secret;
  return bytes(key);
}

function later(fn) {
  internal.enqueue(fn);
}

// Node's CryptoJob: run() does the work now (sync, [err, result]) or on the
// loop, then calls ondone(err, result).
class CryptoJob {
  constructor(mode) {
    this.mode = mode;
    this.ondone = undefined;
  }

  run() {
    if (this.mode === kCryptoJobSync) {
      try {
        return [undefined, this.work()];
      } catch (err) {
        return [err, undefined];
      }
    }
    later(() => {
      let err, result;
      try {
        result = this.work();
      } catch (e) {
        err = e;
      }
      if (typeof this.ondone === 'function') this.ondone(err, result);
    });
    return undefined;
  }
}

// ── Digests ──

// OpenSSL's names for each digest we have, lowercased.
const digestNames = {};
function addDigest(canon, size, block, ...names) {
  for (const n of [canon, ...names]) digestNames[n.toLowerCase()] = { name: canon, size, block };
}
addDigest('md5', 16, 64, 'RSA-MD5', 'md5WithRSAEncryption', 'ssl3-md5', '1.2.840.113549.2.5');
addDigest('sha1', 20, 64, 'SHA-1', 'RSA-SHA1', 'sha1WithRSAEncryption', 'RSA-SHA1-2', 'ssl3-sha1', '1.3.14.3.2.26');
addDigest('sha224', 28, 64, 'SHA-224', 'SHA2-224', 'RSA-SHA224', 'sha224WithRSAEncryption', '2.16.840.1.101.3.4.2.4');
addDigest('sha256', 32, 64, 'SHA-256', 'SHA2-256', 'RSA-SHA256', 'sha256WithRSAEncryption', '2.16.840.1.101.3.4.2.1');
addDigest('sha384', 48, 128, 'SHA-384', 'SHA2-384', 'RSA-SHA384', 'sha384WithRSAEncryption', '2.16.840.1.101.3.4.2.2');
addDigest('sha512', 64, 128, 'SHA-512', 'SHA2-512', 'RSA-SHA512', 'sha512WithRSAEncryption', '2.16.840.1.101.3.4.2.3');
addDigest('ripemd160', 20, 64, 'RIPEMD-160', 'ripemd', 'rmd160', 'RSA-RIPEMD160', 'ripemd160WithRSA', '1.3.36.3.2.1');
for (const [bits, oidEnd] of [[224, 7], [256, 8], [384, 9], [512, 10]]) {
  addDigest(`sha3-${bits}`, bits / 8, 200 - bits / 4, `RSA-SHA3-${bits}`, `id-rsassa-pkcs1-v1_5-with-sha3-${bits}`,
            `2.16.840.1.101.3.4.2.${oidEnd}`);
}
addDigest('md5-sha1', 36, 64);
// In JavaScript (internal/crypto_jshash), as Mbed TLS has none of them.
function addJsDigest(canon, size, block, ...names) {
  addDigest(canon, size, block, ...names);
  for (const n of [canon, ...names]) {
    digestNames[n.toLowerCase()].js = true;
    digestNames[n.toLowerCase()].xof = canon.startsWith('shake');
  }
}
addJsDigest('shake128', 16, 168, 'SHAKE-128', '2.16.840.1.101.3.4.2.11');
addJsDigest('shake256', 32, 136, 'SHAKE-256', '2.16.840.1.101.3.4.2.12');
addJsDigest('sha512-224', 28, 128, 'SHA512-224', 'SHA2-512/224', 'SHA-512/224', 'RSA-SHA512/224',
            'sha512-224WithRSAEncryption', '2.16.840.1.101.3.4.2.5');
addJsDigest('sha512-256', 32, 128, 'SHA512-256', 'SHA2-512/256', 'SHA-512/256', 'RSA-SHA512/256',
            'sha512-256WithRSAEncryption', '2.16.840.1.101.3.4.2.6');
addJsDigest('blake2b512', 64, 128, 'BLAKE2B-512', '1.3.6.1.4.1.1722.12.2.1.16');
addJsDigest('blake2s256', 32, 64, 'BLAKE2S-256', '1.3.6.1.4.1.1722.12.2.2.8');
addJsDigest('sm3', 32, 64, 'RSA-SM3', 'sm3WithRSAEncryption', '1.2.156.10197.1.401');
let jsHash;
const jsMakers = () => (jsHash ??= require('internal/crypto_jshash')).makers;

const hashList = [
  'RSA-MD5', 'RSA-RIPEMD160', 'RSA-SHA1', 'RSA-SHA1-2', 'RSA-SHA224', 'RSA-SHA256', 'RSA-SHA3-224', 'RSA-SHA3-256',
  'RSA-SHA3-384', 'RSA-SHA3-512', 'RSA-SHA384', 'RSA-SHA512', 'id-rsassa-pkcs1-v1_5-with-sha3-224',
  'id-rsassa-pkcs1-v1_5-with-sha3-256', 'id-rsassa-pkcs1-v1_5-with-sha3-384', 'id-rsassa-pkcs1-v1_5-with-sha3-512',
  'md5', 'md5-sha1', 'md5WithRSAEncryption', 'ripemd', 'ripemd160', 'ripemd160WithRSA', 'rmd160', 'sha1',
  'sha1WithRSAEncryption', 'sha224', 'sha224WithRSAEncryption', 'sha256', 'sha256WithRSAEncryption', 'sha3-224',
  'sha3-256', 'sha3-384', 'sha3-512', 'sha384', 'sha384WithRSAEncryption', 'sha512', 'sha512WithRSAEncryption',
  'ssl3-md5', 'ssl3-sha1',
  'RSA-SHA512/224', 'RSA-SHA512/256', 'RSA-SM3', 'blake2b512', 'blake2s256', 'sha512-224',
  'sha512-224WithRSAEncryption', 'sha512-256', 'sha512-256WithRSAEncryption', 'shake128', 'shake256', 'sm3',
  'sm3WithRSAEncryption',
].sort((a, b) => (a < b ? -1 : a > b ? 1 : 0));

function digestInfo(name) {
  if (typeof name !== 'string') return undefined;
  return digestNames[name.toLowerCase()];
}

// A running digest: Mbed TLS's, ours in JavaScript (outLen for a XOF), or
// MD5 and SHA-1 side by side.
function md5sha1(a = nx.mdNew('md5'), b = nx.mdNew('sha1')) {
  return {
    update(d) { return a.update(d) && b.update(d); },
    digest() { return Buffer.concat([Buffer.from(a.digest()), Buffer.from(b.digest())]); },
    copy() { return md5sha1(a.copy(), b.copy()); },
  };
}
function newDigest(info, outLen) {
  if (info.js) return jsMakers()[info.name](outLen);
  if (info.name === 'md5-sha1') return md5sha1();
  const md = nx.mdNew(info.name);
  return {
    md,
    update(d) { return md.update(d); },
    digest() { return Buffer.from(md.digest()); },
    copy() {
      const c = newDigest(info);
      c.md = md.copy();
      const inner = c.md;
      c.update = (d) => inner.update(d);
      c.digest = () => Buffer.from(inner.digest());
      return c;
    },
  };
}

function digestOnce(info, data) {
  const d = newDigest(info);
  d.update(data);
  return d.digest();
}

const invalidDigest = (name) => codeError(TypeError, name === undefined ? 'Invalid digest' : `Invalid digest: ${name}`,
                                          'ERR_CRYPTO_INVALID_DIGEST');

// Node's handles are native objects: inspected, they show no fields.
function hideFields(o) {
  for (const k of Object.keys(o)) Object.defineProperty(o, k, { enumerable: false });
}

class Hash {
  constructor(algorithm, xofLen, algorithmId, cache) {
    if (algorithm instanceof Hash) {
      this._info = algorithm._info;
      this._d = algorithm._d.copy();
      if (xofLen !== undefined && this._info.xof) this._d.outLen = xofLen;
    } else {
      const info = digestInfo(algorithm);
      if (!info) throw new Error('Digest method not supported');
      this._info = info;
      this._d = newDigest(info, info.xof ? xofLen : undefined);
    }
    if (xofLen !== undefined && !this._info.xof && xofLen !== this._info.size) {
      throw osslError('030000B2', 'digital envelope routines', 'not XOF or invalid length',
                      'ERR_OSSL_EVP_NOT_XOF_OR_INVALID_LENGTH');
    }
    this._digest = null;
    hideFields(this);
  }

  update(data, enc) {
    if (this._digest) return false;
    return this._d.update(input(data, enc));
  }

  digest(enc) {
    this._digest ??= this._d.digest();
    return output(Buffer.from(this._digest), enc);
  }
}

class Hmac {
  constructor() {
    this._h = null;
    hideFields(this);
  }

  init(name, key) {
    const info = digestInfo(name);
    if (!info) throw invalidDigest(name);
    if (info.xof) throw new Error('error:00000000:lib(0)::reason(0)');
    this._h = hmacNew(info, secretBytes(key));
  }

  update(data, enc) {
    if (!this._h) return false;
    return this._h.update(input(data, enc));
  }

  digest(enc) {
    let out = Buffer.alloc(0);
    if (this._h) {
      out = Buffer.from(this._h.digest());
      this._h = null;
    }
    return output(out, enc);
  }
}

function oneShotDigest(algorithm, algorithmId, cache, data, outputEncoding) {
  const info = digestInfo(algorithm);
  if (!info) throw new Error(`Digest method ${algorithm} is not supported`);
  const out = digestOnce(info, input(data, 'utf8'));
  return outputEncoding === 'buffer' ? out : out.toString(outputEncoding);
}

class HashJob extends CryptoJob {
  constructor(mode, algorithm, data, length) {
    super(mode);
    this.info = digestInfo(algorithm);
    if (!this.info) throw invalidDigest(algorithm);
    this.data = Buffer.from(bytes(data));
  }

  work() {
    return abOf(digestOnce(this.info, this.data));
  }
}

// HMAC (RFC 2104): Mbed TLS's, or over one of our digests.
function hmacNew(info, key) {
  if (!info.js && info.name !== 'md5-sha1') return nx.hmacNew(info.name, key);
  let k = Buffer.from(key);
  if (k.length > info.block) k = digestOnce(info, k);
  const pad = (b) => Buffer.from(Buffer.concat([k, Buffer.alloc(info.block - k.length)]).map((x) => x ^ b));
  const inner = newDigest(info);
  inner.update(pad(0x36));
  return {
    update(d) { return inner.update(d); },
    digest() {
      const outer = newDigest(info);
      outer.update(pad(0x5c));
      outer.update(inner.digest());
      return outer.digest();
    },
  };
}

function hmacOnce(info, key, data) {
  const h = hmacNew(info, key);
  h.update(data);
  return Buffer.from(h.digest());
}

// PBKDF2 (RFC 8018) on hmacOnce, for the digests Mbed TLS has not.
function pbkdf2Js(info, password, salt, iterations, keylen) {
  const out = [];
  for (let i = 1, have = 0; have < keylen; i++) {
    const n = Buffer.alloc(4);
    n.writeUInt32BE(i);
    let u = hmacOnce(info, password, Buffer.concat([salt, n]));
    const t = Buffer.from(u);
    for (let j = 1; j < iterations; j++) {
      u = hmacOnce(info, password, u);
      for (let x = 0; x < t.length; x++) t[x] ^= u[x];
    }
    out.push(t);
    have += t.length;
  }
  return abOf(Buffer.concat(out).subarray(0, keylen));
}

// ── Key derivation ──

class PBKDF2Job extends CryptoJob {
  constructor(mode, password, salt, iterations, keylen, digest) {
    super(mode);
    this.info = digestInfo(digest);
    if (!this.info) throw invalidDigest(digest);
    this.password = Buffer.from(bytes(password));
    this.salt = Buffer.from(bytes(salt));
    this.iterations = iterations;
    this.keylen = keylen;
  }

  work() {
    if (this.keylen === 0) return new ArrayBuffer(0);
    if (this.info.xof) throw new Error('Deriving bits failed');
    if (this.info.js || this.info.name === 'md5-sha1') {
      return pbkdf2Js(this.info, this.password, this.salt, this.iterations, this.keylen);
    }
    const r = nx.pbkdf2(this.info.name, this.password, this.salt, this.iterations, this.keylen);
    if (typeof r === 'number' || r == null) throw new Error('PBKDF2 failed');
    return r;
  }
}

class HKDFJob extends CryptoJob {
  constructor(mode, hash, key, salt, info, length) {
    super(mode);
    this.info = digestInfo(hash);
    if (!this.info) throw invalidDigest(hash);
    if (length > 255 * this.info.size) throw codeError(RangeError, 'Invalid key length', 'ERR_CRYPTO_INVALID_KEYLEN');
    this.key = Buffer.from(secretBytes(key));
    this.salt = Buffer.from(bytes(salt));
    this.extra = Buffer.from(bytes(info));
    this.length = length;
  }

  work() {
    if (this.length === 0) return new ArrayBuffer(0);
    if (this.info.xof) throw new Error('Deriving bits failed');
    // An empty key is fine for HKDF, as OpenSSL takes it.
    const salt = this.salt.length ? this.salt : Buffer.alloc(this.info.size);
    const prk = hmacOnce(this.info, salt, this.key);
    const out = [];
    let t = Buffer.alloc(0);
    for (let i = 1, have = 0; have < this.length; i++) {
      t = hmacOnce(this.info, prk, Buffer.concat([t, this.extra, Buffer.from([i])]));
      out.push(t);
      have += t.length;
    }
    return abOf(Buffer.concat(out).subarray(0, this.length));
  }
}

const scryptError = () => codeError(RangeError,
                                    'Invalid scrypt params: error:030000AC:digital envelope routines::memory limit exceeded',
                                    'ERR_CRYPTO_INVALID_SCRYPT_PARAMS');

class ScryptJob extends CryptoJob {
  constructor(mode, password, salt, N, r, p, maxmem, keylen) {
    super(mode);
    // EVP_PBE_scrypt's checks.
    const pow2 = N > 1 && (N & (N - 1)) === 0;
    const mem = 128 * r * p + 32 * r * (N + 2) * 4;
    if (!pow2 || r < 1 || p < 1 || r * p >= 2 ** 30 || (16 * r <= 30 && N >= 2 ** (16 * r)) || mem > maxmem)
      throw scryptError();
    this.password = Buffer.from(bytes(password));
    this.salt = Buffer.from(bytes(salt));
    Object.assign(this, { N, r, p, keylen });
  }

  work() {
    const B = nx.pbkdf2('sha256', this.password, this.salt, 1, this.p * 128 * this.r);
    const mixed = nx.scryptMix(B, this.N, this.r);
    if (this.keylen === 0) return new ArrayBuffer(0);
    return nx.pbkdf2('sha256', this.password, mixed, 1, this.keylen);
  }
}

// ── Random ──

class RandomBytesJob extends CryptoJob {
  constructor(mode, buf, offset, size) {
    super(mode);
    this.buf = buf;
    this.offset = offset;
    this.size = size;
  }

  work() {
    if (this.size > 0) {
      const target = this.buf instanceof ArrayBuffer ? new Uint8Array(this.buf) :
        new Uint8Array(this.buf.buffer, this.buf.byteOffset, this.buf.byteLength);
      target.set(new Uint8Array(nx.randomBytes(this.size)), this.offset);
    }
    return undefined;
  }
}

const toBig = (b) => {
  const h = Buffer.from(b).toString('hex');
  return h ? BigInt('0x' + h) : 0n;
};
function fromBig(v, len) {
  let h = v.toString(16);
  if (h.length & 1) h = '0' + h;
  const b = Buffer.from(h, 'hex');
  return len !== undefined && b.length < len ? Buffer.concat([Buffer.alloc(len - b.length), b]) : b;
}

function isPrime(v, checks = 0) {
  if (v < 2n) return false;
  if (v < 4n) return true;
  if (!(v & 1n)) return false;
  return nx.bnIsPrime(fromBig(v), checks);
}

function randomBig(bits) {
  const bytesNeeded = Math.ceil(bits / 8);
  const b = Buffer.from(nx.randomBytes(bytesNeeded));
  const extra = bytesNeeded * 8 - bits;
  if (extra) b[0] &= 0xff >> extra;
  return toBig(b);
}

class RandomPrimeJob extends CryptoJob {
  constructor(mode, bits, safe, add, rem) {
    super(mode);
    this.bits = bits;
    this.safe = !!safe;
    this.add = add === undefined ? undefined : toBig(bytes(add));
    this.rem = rem === undefined ? undefined : toBig(bytes(rem));
    if (this.add !== undefined) {
      if (this.add === 0n || BigInt(bits) < BigInt(this.add.toString(2).length)) {
        throw codeError(RangeError, 'invalid options.add', 'ERR_OUT_OF_RANGE');
      }
      if (this.rem !== undefined && this.rem >= this.add) {
        throw codeError(RangeError, 'invalid options.rem', 'ERR_OUT_OF_RANGE');
      }
    }
  }

  work() {
    const bits = this.bits;
    if (bits < 2 || (this.safe && bits < 3)) {
      throw osslError('0300006B', 'bignum routines', 'bits too small', 'ERR_OSSL_BN_BITS_TOO_SMALL');
    }
    if (this.add === undefined && bits >= 3) {
      const r = nx.bnGenPrime(bits, this.safe);
      if (typeof r !== 'number') return r;
    }
    // BN_generate_prime_ex with add (and rem): p % add == rem (1, or 3
    // for a safe prime, if no rem).
    const add = this.add ?? 2n;
    const rem = this.rem ?? (this.add === undefined ? 1n : this.safe ? 3n : 1n);
    const top = 1n << BigInt(bits - 1);
    for (;;) {
      let p = randomBig(bits) | top;
      p = p - (p % add) + rem;
      if (p < top) p += add;
      for (; p.toString(2).length === bits; p += add) {
        if (isPrime(p) && (!this.safe || isPrime((p - 1n) / 2n))) return abOf(fromBig(p));
      }
    }
  }
}

class CheckPrimeJob extends CryptoJob {
  constructor(mode, candidate, checks) {
    super(mode);
    this.candidate = toBig(bytes(candidate));
    this.checks = checks;
  }

  work() {
    return isPrime(this.candidate, this.checks);
  }
}

class SecretKeyGenJob extends CryptoJob {
  constructor(mode, length) {
    super(mode);
    this.length = length;
  }

  work() {
    return handleOf(secretData(Buffer.from(nx.randomBytes(Math.floor(this.length / 8)))));
  }
}

function secureBuffer(n) {
  return new Uint8Array(n);
}

function timingSafeEqual(a, b) {
  const x = bytes(a), y = bytes(b);
  if (x.length !== y.length) {
    throw codeError(RangeError, 'Input buffers must have the same byte length', 'ERR_CRYPTO_TIMING_SAFE_EQUAL_LENGTH');
  }
  let diff = 0;
  for (let i = 0; i < x.length; i++) diff |= x[i] ^ y[i];
  return diff === 0;
}

// ── Ciphers ──

// Mbed TLS's modes, as nx.cipherNew numbers them.
const M = {
  ecb: 1, cbc: 2, cfb: 3, cfb8: 4, cfb1: 5, ofb: 6, ctr: 7, xts: 8, gcm: 9, ccm: 10, wrap: 11, wrappad: 12,
  stream: 13, chachapoly: 14, ocb: 15, des3wrap: 16,
};

// Each cipher: OpenSSL's short name (lowercased), nid, block size, IV and
// key lengths, its mode as getCipherInfo says it, and how we run it.
const cipherTable = {};
function addCipher(names, sn, nid, block, iv, key, mode, algo, m, extra) {
  const c = { name: sn.toLowerCase(), sn, nid, block, iv, key, mode, algo, m, lname: names[0], ...extra };
  for (const n of names) cipherTable[n.toLowerCase()] = c;
  cipherTable[c.name] ??= c;
}
const aesNids = {
  128: { cbc: 419, ccm: 896, cfb: 421, cfb1: 650, cfb8: 653, ctr: 904, ecb: 418, gcm: 895, ofb: 420, xts: 913,
         wrap: 788, wrappad: 897, ocb: 958, sha1: 916, sha256: 948 },
  192: { cbc: 423, ccm: 899, cfb: 425, cfb1: 651, cfb8: 654, ctr: 905, ecb: 422, gcm: 898, ofb: 424, wrap: 789,
         wrappad: 900, ocb: 959 },
  256: { cbc: 427, ccm: 902, cfb: 429, cfb1: 652, cfb8: 655, ctr: 906, ecb: 426, gcm: 901, ofb: 428, xts: 914,
         wrap: 790, wrappad: 903, ocb: 960, sha1: 918, sha256: 950 },
};
for (const bits of [128, 192, 256]) {
  const k = bits / 8, n = aesNids[bits];
  const a = `aes-${bits}`, A = a.toUpperCase();
  addCipher([`${a}-cbc`, `aes${bits}`], `${A}-CBC`, n.cbc, 16, 16, k, 'cbc', 'aes', M.cbc);
  addCipher([`${a}-ccm`, `id-aes${bits}-CCM`], `id-aes${bits}-CCM`, n.ccm, 1, 12, k, 'ccm', 'aes', M.ccm);
  addCipher([`${a}-cfb`], `${A}-CFB`, n.cfb, 1, 16, k, 'cfb', 'aes', M.cfb);
  addCipher([`${a}-cfb1`], `${A}-CFB1`, n.cfb1, 1, 16, k, 'cfb', 'aes', M.cfb1);
  addCipher([`${a}-cfb8`], `${A}-CFB8`, n.cfb8, 1, 16, k, 'cfb', 'aes', M.cfb8);
  addCipher([`${a}-ctr`], `${A}-CTR`, n.ctr, 1, 16, k, 'ctr', 'aes', M.ctr);
  addCipher([`${a}-ecb`], `${A}-ECB`, n.ecb, 16, 0, k, 'ecb', 'aes', M.ecb);
  addCipher([`${a}-gcm`, `id-aes${bits}-GCM`], `id-aes${bits}-GCM`, n.gcm, 1, 12, k, 'gcm', 'aes', M.gcm);
  addCipher([`${a}-ocb`], `${A}-OCB`, n.ocb, 16, 12, k, 'ocb', 'aes', M.ocb);
  addCipher([`${a}-ofb`], `${A}-OFB`, n.ofb, 1, 16, k, 'ofb', 'aes', M.ofb);
  if (n.xts) addCipher([`${a}-xts`], `${A}-XTS`, n.xts, 1, 16, 2 * k, 'xts', 'aes', M.xts);
  addCipher([`id-aes${bits}-wrap`, `aes${bits}-wrap`], `id-aes${bits}-wrap`, n.wrap, 8, 8, k, 'wrap', 'aes', M.wrap);
  addCipher([`id-aes${bits}-wrap-pad`, `aes${bits}-wrap-pad`], `id-aes${bits}-wrap-pad`, n.wrappad, 8, 4, k, 'wrap',
            'aes', M.wrappad);
  // The stitched AES-CBC with HMAC (for TLS records): on its own, plain
  // CBC on whole blocks, without padding.
  for (const [hmac, nid] of [['sha1', n.sha1], ['sha256', n.sha256]]) {
    if (nid) addCipher([`${a}-cbc-hmac-${hmac}`], `${A}-CBC-HMAC-${hmac.toUpperCase()}`, nid, 16, 16, k, 'cbc', 'aes',
                       M.cbc, { whole: true });
  }
}
// ARIA, Camellia and SM4: the same block modes on other block ciphers.
const ariaNids = { 128: 1065, 192: 1070, 256: 1075 };
const ariaAead = { 128: [1123, 1120], 192: [1124, 1121], 256: [1125, 1122] };
const camelliaNids = {
  128: { cbc: 751, cfb: 757, cfb1: 760, cfb8: 763, ctr: 963, ecb: 754, ofb: 766 },
  192: { cbc: 752, cfb: 758, cfb1: 761, cfb8: 764, ctr: 967, ecb: 755, ofb: 767 },
  256: { cbc: 753, cfb: 759, cfb1: 762, cfb8: 765, ctr: 971, ecb: 756, ofb: 768 },
};
function addBlockModes(algo, prefix, k, nids, modes) {
  const P = prefix.toUpperCase();
  for (const mode of modes) {
    const block = mode === 'cbc' || mode === 'ecb' ? 16 : 1;
    const names = [`${prefix}-${mode}`];
    if (mode === 'cbc') names.push(prefix.replace(/-/g, ''));
    const kind = mode.startsWith('cfb') ? 'cfb' : mode;
    addCipher(names, `${P}-${mode.toUpperCase()}`, nids[mode], block, mode === 'ecb' ? 0 : 16, k, kind, algo, M[mode]);
  }
}
for (const bits of [128, 192, 256]) {
  const k = bits / 8, b = ariaNids[bits];
  // ARIA's nids: ecb, cbc, cfb, ofb, ctr in a row, then cfb1 and cfb8 apart.
  const an = { ecb: b, cbc: b + 1, cfb: b + 2, ofb: b + 3, ctr: b + 4,
               cfb1: 1080 + (bits - 128) / 64, cfb8: 1083 + (bits - 128) / 64 };
  addBlockModes('aria', `aria-${bits}`, k, an, ['cbc', 'cfb', 'cfb1', 'cfb8', 'ctr', 'ecb', 'ofb']);
  addCipher([`aria-${bits}-gcm`], `ARIA-${bits}-GCM`, ariaAead[bits][0], 1, 12, k, 'gcm', 'aria', M.gcm);
  addCipher([`aria-${bits}-ccm`], `ARIA-${bits}-CCM`, ariaAead[bits][1], 1, 12, k, 'ccm', 'aria', M.ccm);
  addBlockModes('camellia', `camellia-${bits}`, k, camelliaNids[bits], ['cbc', 'cfb', 'cfb1', 'cfb8', 'ctr', 'ecb', 'ofb']);
}
addBlockModes('sm4', 'sm4', 16, { ecb: 1133, cbc: 1134, ofb: 1135, cfb: 1137, ctr: 1139 },
              ['cbc', 'cfb', 'ctr', 'ecb', 'ofb']);
cipherTable.sm4 = cipherTable['sm4-cbc'];
addCipher(['chacha20'], 'ChaCha20', 1019, 1, 16, 32, 'stream', 'chacha20', M.stream);
addCipher(['chacha20-poly1305'], 'ChaCha20-Poly1305', 1018, 1, 12, 32, 'stream', 'chacha20', M.chachapoly);
addCipher(['des-ede', 'des-ede-ecb'], 'DES-EDE', 32, 8, 0, 16, 'ecb', 'des-ede', M.ecb);
addCipher(['des-ede-cbc'], 'DES-EDE-CBC', 43, 8, 8, 16, 'cbc', 'des-ede', M.cbc);
addCipher(['des-ede-cfb'], 'DES-EDE-CFB', 60, 1, 8, 16, 'cfb', 'des-ede', M.cfb);
addCipher(['des-ede-ofb'], 'DES-EDE-OFB', 62, 1, 8, 16, 'ofb', 'des-ede', M.ofb);
addCipher(['des-ede3', 'des-ede3-ecb'], 'DES-EDE3', 33, 8, 0, 24, 'ecb', 'des-ede3', M.ecb);
addCipher(['des-ede3-cbc', 'des3'], 'DES-EDE3-CBC', 44, 8, 8, 24, 'cbc', 'des-ede3', M.cbc);
addCipher(['des-ede3-cfb'], 'DES-EDE3-CFB', 61, 1, 8, 24, 'cfb', 'des-ede3', M.cfb);
addCipher(['des-ede3-cfb1'], 'DES-EDE3-CFB1', 658, 1, 8, 24, 'cfb', 'des-ede3', M.cfb1);
addCipher(['des-ede3-cfb8'], 'DES-EDE3-CFB8', 659, 1, 8, 24, 'cfb', 'des-ede3', M.cfb8);
addCipher(['des-ede3-ofb'], 'DES-EDE3-OFB', 63, 1, 8, 24, 'ofb', 'des-ede3', M.ofb);
addCipher(['des3-wrap', 'id-smime-alg-CMS3DESwrap'], 'id-smime-alg-CMS3DESwrap', 246, 8, 0, 24, 'wrap', 'des-ede3',
          M.des3wrap);

// getCiphers(), as Node 22 on OpenSSL 3 lists them.
const cipherList = (() => {
  const l = ['chacha20', 'chacha20-poly1305', 'des-ede', 'des-ede-cbc', 'des-ede-cfb', 'des-ede-ecb', 'des-ede-ofb',
             'des-ede3', 'des-ede3-cbc', 'des-ede3-cfb', 'des-ede3-cfb1', 'des-ede3-cfb8', 'des-ede3-ecb', 'des-ede3-ofb',
             'des3', 'des3-wrap', 'id-smime-alg-CMS3DESwrap', 'sm4', 'sm4-cbc', 'sm4-cfb', 'sm4-ctr', 'sm4-ecb',
             'sm4-ofb'];
  for (const bits of [128, 192, 256]) {
    for (const m of ['cbc', 'ccm', 'cfb', 'cfb1', 'cfb8', 'ctr', 'ecb', 'gcm', 'ocb', 'ofb']) l.push(`aes-${bits}-${m}`);
    if (bits !== 192) l.push(`aes-${bits}-xts`, `aes-${bits}-cbc-hmac-sha1`, `aes-${bits}-cbc-hmac-sha256`);
    l.push(`aes${bits}`, `aes${bits}-wrap`, `aes${bits}-wrap-pad`, `id-aes${bits}-CCM`, `id-aes${bits}-GCM`,
           `id-aes${bits}-wrap`, `id-aes${bits}-wrap-pad`, `aria${bits}`, `camellia${bits}`);
    for (const m of ['cbc', 'ccm', 'cfb', 'cfb1', 'cfb8', 'ctr', 'ecb', 'gcm', 'ofb']) l.push(`aria-${bits}-${m}`);
    for (const m of ['cbc', 'cfb', 'cfb1', 'cfb8', 'ctr', 'ecb', 'ofb']) l.push(`camellia-${bits}-${m}`);
  }
  return l.sort();
})();

// What OpenSSL knows by name but has only in its legacy provider: these
// fail as "unsupported", not as unknown.
const legacyCiphers = /^(des(-(cbc|ecb|cfb|cfb1|cfb8|ofb))?|desx(-cbc)?|bf(-(cbc|ecb|cfb|ofb))?|blowfish|rc4(-40|-hmac-md5)?|rc2(-(cbc|ecb|cfb|ofb|40-cbc|64-cbc))?|cast5?(-(cbc|ecb|cfb|ofb))?|seed(-(cbc|ecb|cfb|ofb))?|idea(-(cbc|ecb|cfb|ofb))?)$/;

function cipherByName(name) {
  return typeof name === 'string' ? cipherTable[name.toLowerCase()] : undefined;
}

const unknownCipher = () => codeError(Error, 'Unknown cipher', 'ERR_CRYPTO_UNKNOWN_CIPHER');
const unsupportedCipher = () => osslError('0308010C', 'digital envelope routines', 'unsupported',
                                          'ERR_OSSL_EVP_UNSUPPORTED');
const invalidIv = () => codeError(TypeError, 'Invalid initialization vector', 'ERR_CRYPTO_INVALID_IV');
const invalidTag = (msg) => codeError(TypeError, msg, 'ERR_CRYPTO_INVALID_AUTH_TAG');
const isAead = (c) => c.mode === 'gcm' || c.mode === 'ccm' || c.mode === 'ocb' || c.m === M.chachapoly;
const validGcmTag = (n) => n === 4 || n === 8 || (n >= 12 && n <= 16);

// The helpers keyobj.js uses for encrypted keys.
const cipherHelpers = {
  run(name, key, iv, data, encrypt) {
    const c = cipherByName(name);
    if (!c) return null;
    const h = nx.cipherNew(c.algo, c.m, encrypt, key, iv, -1);
    if (typeof h === 'number') return null;
    if (c.whole) h.setPadding(false);
    const a = h.update(data);
    if (typeof a === 'number') return null;
    const b = h.final();
    if (typeof b === 'number') return null;
    return Buffer.concat([Buffer.from(a), Buffer.from(b)]);
  },
  info(name) {
    const c = cipherByName(name);
    if (!c) return null;
    return { name: c.lname, lname: c.lname, sn: c.sn, keyLength: c.key, ivLength: c.iv, mode: c.mode, m: c.m,
             whole: !!c.whole };
  },
  canonical(name) {
    const c = cipherByName(name);
    if (!c) throw legacyCiphers.test(String(name).toLowerCase()) ? unsupportedCipher() : unknownCipher();
    return c.lname;
  },
  unknownCipher,
};

class CipherBase {
  constructor(isCipher) {
    this._encrypt = !!isCipher;
    this._h = null;
    this._c = null;
    this._tagLen = -1;
    this._tag = undefined;
    this._tagState = 0;   // 0 unknown, 1 known (decrypt), 2 passed
    this._pendingAuthFailed = false;
    this._maxMessage = Infinity;
    hideFields(this);
  }

  init(cipher, key, authTagLength) {
    // createCipher() without an IV is gone from Node.
    throw unknownCipher();
  }

  initiv(name, key, iv, authTagLength) {
    const c = cipherByName(name);
    if (!c) throw legacyCiphers.test(String(name).toLowerCase()) ? unsupportedCipher() : unknownCipher();
    const ivb = iv === null || iv === undefined ? Buffer.alloc(0) : bytes(iv);
    const hasIv = ivb.length > 0;
    if (!hasIv && c.iv !== 0) throw invalidIv();
    if (!isAead(c) && hasIv && ivb.length !== c.iv) throw invalidIv();
    if (c.m === M.chachapoly && ivb.length !== 12) throw invalidIv();
    if (isAead(c)) {
      if (c.mode === 'ccm' && (ivb.length < 7 || ivb.length > 13)) throw invalidIv();
      if (c.mode === 'ocb' && ivb.length > 15) throw invalidIv();
      if (c.mode === 'gcm' && ivb.length > 128) throw invalidIv();
      if (c.mode === 'gcm') {
        if (authTagLength !== -1) {
          if (!validGcmTag(authTagLength)) throw invalidTag(`Invalid authentication tag length: ${authTagLength}`);
          this._tagLen = authTagLength;
        }
      } else {
        if (authTagLength === -1) {
          if (c.m === M.chachapoly) authTagLength = 16;
          else throw invalidTag(`authTagLength required for ${name}`);
        }
        // OCB takes a tag of no length here, and fails at the first update.
        const ok = c.mode === 'ccm' ? authTagLength >= 4 && authTagLength <= 16 && !(authTagLength & 1) :
          authTagLength >= (c.mode === 'ocb' ? 0 : 1) && authTagLength <= 16;
        if (!ok) throw invalidTag(`Invalid authentication tag length: ${authTagLength}`);
        this._tagLen = authTagLength;
        if (c.mode === 'ccm') {
          this._maxMessage = 2147483647;
          if (ivb.length === 12) this._maxMessage = 16777215;
          if (ivb.length === 13) this._maxMessage = 65535;
        }
      }
    }
    const k = secretBytes(key);
    if (k.length !== c.key) throw codeError(RangeError, 'Invalid key length', 'ERR_CRYPTO_INVALID_KEYLEN');
    if (c.mode === 'xts' && Buffer.compare(k.subarray(0, k.length / 2), k.subarray(k.length / 2)) === 0) {
      throw osslError('1C800095', 'Provider routines', 'xts duplicated keys', 'ERR_OSSL_XTS_DUPLICATED_KEYS');
    }
    const tagLen = this._tagLen === -1 ? 16 : this._tagLen;
    const h = nx.cipherNew(c.algo, c.m, this._encrypt, k, ivb, tagLen);
    if (typeof h === 'number') throw new Error('Failed to initialize cipher');
    if (c.whole) h.setPadding(false);
    this._h = h;
    this._c = c;
  }

  _passTag() {
    if (this._tagState === 1) {
      this._h.setTag(this._tag);
      this._tagState = 2;
    }
  }

  update(data, enc) {
    const buf = input(data, enc);
    if (!this._h) throw new Error('Trying to add data in unsupported state');
    if (this._c.mode === 'ccm' && buf.length > this._maxMessage) {
      throw codeError(RangeError, 'Invalid message length', 'ERR_CRYPTO_INVALID_MESSAGELEN');
    }
    if (!this._encrypt && isAead(this._c)) this._passTag();
    if (this._c.whole && buf.length % 16) throw new Error('Trying to add data in unsupported state');
    const r = this._h.update(buf);
    if (typeof r === 'number') {
      if (!this._encrypt && this._c.mode === 'ccm' && r === -3) {
        this._pendingAuthFailed = true;
        return Buffer.alloc(0);
      }
      throw new Error('Trying to add data in unsupported state');
    }
    return Buffer.from(r);
  }

  final() {
    if (!this._h) throw codeError(Error, 'Invalid state', 'ERR_CRYPTO_INVALID_STATE');
    const c = this._c;
    const aead = isAead(c);
    if (!this._encrypt && aead) this._passTag();
    let ok = true;
    let out = Buffer.alloc(0);
    let err;
    if (!this._encrypt && aead && this._tagState === 0) {
      ok = false;
    } else if (!this._encrypt && c.mode === 'ccm') {
      const r = this._h.final();
      ok = !this._pendingAuthFailed && typeof r !== 'number';
    } else {
      const r = this._h.final();
      if (typeof r === 'number') {
        ok = false;
        if (r === -1) err = osslError('1C800064', 'Provider routines', 'bad decrypt', 'ERR_OSSL_BAD_DECRYPT');
        else if (r === -2) {
          err = osslError('1C80006B', 'Provider routines', 'wrong final block length',
                          'ERR_OSSL_WRONG_FINAL_BLOCK_LENGTH');
        }
      } else {
        out = Buffer.from(r);
        if (this._encrypt && aead) {
          const tag = this._h.getTag();
          const len = this._tagLen === -1 ? 16 : this._tagLen;
          this._tag = tag ? Buffer.from(tag).subarray(0, len) : undefined;
          this._tagLen = len;
        }
      }
    }
    this._h = null;
    if (!ok) throw err || new Error(aead ? 'Unsupported state or unable to authenticate data' : 'Unsupported state');
    return out;
  }

  setAutoPadding(on) {
    if (!this._h) return false;
    if (this._c.whole) return true;
    return this._h.setPadding(!!on);
  }

  getAuthTag() {
    if (this._h || !this._encrypt || this._tag === undefined) return undefined;
    return Buffer.from(this._tag);
  }

  setAuthTag(tag) {
    if (!this._h || !isAead(this._c) || this._encrypt || this._tagState !== 0) return false;
    const t = bytes(tag);
    const n = t.length;
    let valid;
    if (this._c.mode === 'gcm') valid = (this._tagLen === -1 || this._tagLen === n) && validGcmTag(n);
    else valid = this._tagLen === n;
    if (!valid) throw invalidTag(`Invalid authentication tag length: ${n}`);
    if (this._c.mode === 'gcm' && this._tagLen === -1 && n !== 16) {
      process.emitWarning('Using AES-GCM authentication tags of less than 128 bits without specifying the ' +
                          'authTagLength option when initializing decryption is deprecated.',
                          'DeprecationWarning', 'DEP0182');
    }
    this._tagLen = n;
    this._tag = Buffer.from(t);
    this._tagState = 1;
    return true;
  }

  setAAD(aad, plaintextLength) {
    if (!this._h || !isAead(this._c)) return false;
    if (this._c.mode === 'ccm') {
      if (plaintextLength < 0) {
        throw codeError(TypeError, 'options.plaintextLength required for CCM mode with AAD', 'ERR_MISSING_ARGS');
      }
      if (plaintextLength > this._maxMessage) return false;
      if (!this._encrypt) this._passTag();
    }
    return this._h.setAAD(bytes(aad), plaintextLength);
  }
}

function getCiphers() {
  return cipherList.slice();
}

function getCipherInfo(target, nameOrNid, keyLength, ivLength) {
  let c;
  if (typeof nameOrNid === 'string') c = cipherByName(nameOrNid);
  else c = Object.values(cipherTable).find((x) => x.nid === nameOrNid);
  if (!c) return undefined;
  let key = c.key, iv = c.iv;
  if (typeof keyLength === 'number') {
    if (keyLength !== c.key) return undefined;
    key = keyLength;
  }
  if (typeof ivLength === 'number') {
    if (c.mode === 'ccm') {
      if (ivLength < 7 || ivLength > 13) return undefined;
    } else if (c.mode === 'gcm') {
      if (ivLength < 1 || ivLength > 128) return undefined;
    } else if (c.mode === 'ocb') {
      if (ivLength < 1 || ivLength > 15) return undefined;
    } else if (ivLength !== c.iv) {
      return undefined;
    }
    iv = ivLength;
  }
  target.mode = c.mode;
  target.name = c.name;
  target.nid = c.nid;
  if (c.mode !== 'stream') target.blockSize = c.block;
  if (iv !== 0) target.ivLength = iv;
  target.keyLength = key;
  return target;
}

module.exports = {
  constants, kCryptoJobAsync, kCryptoJobSync, parseEncoding, input, output, secretBytes, CryptoJob, later, hideFields,
  digestInfo, digestOnce, newDigest, invalidDigest, hmacOnce, toBig, fromBig, isPrime, randomBig, cipherHelpers,
  cipherByName, Hash, Hmac, HashJob, oneShotDigest, PBKDF2Job, HKDFJob, ScryptJob, RandomBytesJob, RandomPrimeJob,
  CheckPrimeJob, SecretKeyGenJob, secureBuffer, timingSafeEqual, CipherBase, getCiphers, getCipherInfo,
  getHashes: () => hashList.slice(),
  getCachedAliases: () => ({}),
  KeyObjectHandle, createNativeKeyObjectClass,
  kKeyTypeSecret, kKeyTypePublic, kKeyTypePrivate, kKeyFormatDER, kKeyFormatPEM, kKeyFormatJWK,
  kKeyEncodingPKCS1, kKeyEncodingPKCS8, kKeyEncodingSPKI, kKeyEncodingSEC1,
  kKeyVariantRSA_SSA_PKCS1_v1_5: 0, kKeyVariantRSA_PSS: 1, kKeyVariantRSA_OAEP: 2,
  kKeyVariantAES_CTR_128: 0, kKeyVariantAES_CTR_192: 1, kKeyVariantAES_CTR_256: 2,
  kKeyVariantAES_CBC_128: 3, kKeyVariantAES_CBC_192: 4, kKeyVariantAES_CBC_256: 5,
  kKeyVariantAES_GCM_128: 6, kKeyVariantAES_GCM_192: 7, kKeyVariantAES_GCM_256: 8,
  kKeyVariantAES_KW_128: 9, kKeyVariantAES_KW_192: 10, kKeyVariantAES_KW_256: 11,
  kSigEncDER: 0, kSigEncP1363: 1, kSignJobModeSign: 0, kSignJobModeVerify: 1,
  kWebCryptoKeyFormatRaw: 0, kWebCryptoKeyFormatPKCS8: 1, kWebCryptoKeyFormatSPKI: 2, kWebCryptoKeyFormatJWK: 3,
  kWebCryptoCipherEncrypt: 0, kWebCryptoCipherDecrypt: 1,
  EVP_PKEY_ED25519: 1087, EVP_PKEY_ED448: 1088, EVP_PKEY_X25519: 1034, EVP_PKEY_X448: 1035,
  OPENSSL_EC_EXPLICIT_CURVE: 0, OPENSSL_EC_NAMED_CURVE: 1, RSA_PKCS1_PSS_PADDING: 6,
  X509_CHECK_FLAG_ALWAYS_CHECK_SUBJECT: 1, X509_CHECK_FLAG_NO_WILDCARDS: 2,
  X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS: 4, X509_CHECK_FLAG_MULTI_LABEL_WILDCARDS: 8,
  X509_CHECK_FLAG_SINGLE_LABEL_SUBDOMAINS: 16, X509_CHECK_FLAG_NEVER_CHECK_SUBJECT: 32,
  getFipsCrypto: () => 0,
  setFipsCrypto(on) {
    if (on) {
      throw osslError('12800067', 'DSO support routines', 'could not load the shared library',
                      'ERR_OSSL_DSO_COULD_NOT_LOAD_THE_SHARED_LIBRARY');
    }
  },
  testFipsCrypto: () => false,
  setEngine() {
    throw codeError(Error, 'Custom engines not supported by this OpenSSL', 'ERR_CRYPTO_CUSTOM_ENGINE_NOT_SUPPORTED');
  },
  secureHeapUsed: () => undefined,
  getOpenSSLSecLevelCrypto: () => 1,
};

// The rest: signatures, RSA encryption, Diffie-Hellman, key generation,
// Web Crypto's jobs and certificates.
Object.assign(module.exports, require('internal/crypto_binding_pk'));
